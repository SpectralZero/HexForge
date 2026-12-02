/*
 * umf_thread_freezer.c — Freeze/resume all threads in the process
 *
 * Used during hook installation and uninstallation to ensure
 * atomic code patching. The calling thread is excluded from freezing.
 *
 * WARNING: SuspendThread is inherently dangerous. See §1 of spec
 * for the rule: NO allocation, logging, or lock-taking while
 * threads are frozen. This file only provides the freeze/resume
 * mechanism — the caller is responsible for the freeze-window rules.
 *
 * Contract: the freeze is reported as successful only when it is COMPLETE.
 * A partial freeze is a failure, because an unsuspended thread can execute
 * the very bytes the caller is about to overwrite. Threads that exited while
 * we were enumerating are benign and are verified as exited rather than
 * guessed at.
 */

#include "umf/umf.h"
#include <tlhelp32.h>

/* True when the thread is still running, so failing to suspend it matters.
 * Uses the exit code rather than assuming: GetExitCodeThread also succeeds
 * for a terminated thread, returning something other than STILL_ACTIVE. */
static bool thread_may_still_run(HANDLE thread) {
    DWORD code = 0;
    if (!GetExitCodeThread(thread, &code)) return true; /* cannot prove dead */
    return code == STILL_ACTIVE;
}

bool umf_freeze_all_threads(UmfThreadFreezer* freezer) {
    memset(freezer, 0, sizeof(*freezer));
    freezer->owner_thread_id = GetCurrentThreadId();

    DWORD pid = GetCurrentProcessId();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    THREADENTRY32 te;
    te.dwSize = sizeof(te);

    if (!Thread32First(snap, &te)) {
        /* An empty snapshot means there is nothing to freeze; that is a
         * complete freeze, not a failure. */
        bool empty = (GetLastError() == ERROR_NO_MORE_FILES);
        CloseHandle(snap);
        return empty;
    }

    do {
        if (te.th32OwnerProcessID != pid) continue;
        if (te.th32ThreadID == freezer->owner_thread_id) continue;

        if (freezer->count >= UMF_MAX_THREADS) {
            /* At least one other live thread was never attempted. */
            freezer->truncated = true;
            break;
        }

        HANDLE hThread = OpenThread(
            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION,
            FALSE, te.th32ThreadID);
        if (!hThread) {
            /* ERROR_INVALID_PARAMETER: the TID no longer exists (benign).
             * Anything else, notably ERROR_ACCESS_DENIED, is a live thread we
             * cannot control (fatal). */
            if (GetLastError() != ERROR_INVALID_PARAMETER) freezer->failed++;
            continue;
        }

        DWORD result = SuspendThread(hThread);
        if (result == (DWORD)-1) {
            /* Only benign if the thread is demonstrably gone. */
            if (thread_may_still_run(hThread)) freezer->failed++;
            CloseHandle(hThread);
            continue;
        }

        freezer->thread_ids[freezer->count] = te.th32ThreadID;
        freezer->thread_handles[freezer->count] = hThread;
        freezer->count++;
    } while (Thread32Next(snap, &te));

    CloseHandle(snap);

    /* Resume exactly what was suspended even on failure; the caller relies on
     * the recorded handles. The return value describes safety, not cleanup. */
    return freezer->failed == 0 && !freezer->truncated;
}

void umf_resume_all_threads(UmfThreadFreezer* freezer) {
    for (int i = 0; i < freezer->count; i++) {
        ResumeThread(freezer->thread_handles[i]);
        CloseHandle(freezer->thread_handles[i]);
        freezer->thread_handles[i] = NULL;
    }
    freezer->count = 0;
}

bool umf_any_thread_in_range(const UmfThreadFreezer* freezer,
                              uintptr_t range_start,
                              uintptr_t range_end) {
    for (int i = 0; i < freezer->count; i++) {
        CONTEXT ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_CONTROL;

        if (!GetThreadContext(freezer->thread_handles[i], &ctx))
            continue;

        uintptr_t rip = (uintptr_t)ctx.Rip;
        if (rip >= range_start && rip < range_end)
            return true;
    }
    return false;
}
