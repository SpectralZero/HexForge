#include "patch_fixture.hpp"

#include <cstdio>
#include <cwchar>

extern "C" int hx_fixture_site() noexcept;
extern "C" void hx_fixture_leaf_poll(void*) noexcept;
#pragma comment(linker, "/EXPORT:hx_fixture_site")
#pragma comment(linker, "/EXPORT:hx_fixture_leaf_poll")

extern "C" {
__declspec(dllexport) unsigned char hx_fixture_data_decoy[32] = {0x13, 0x57, 0x9b, 0xdf};
}

namespace {
using hx::fixture::SharedState;
using hx::fixture::Status;

constexpr DWORD kPersistentWorkers = 4;
constexpr DWORD kChurnCalls = 4096;
SharedState* gShared = nullptr; // Set before thread creation, cleared after all joins.

struct WorkerContext {
    SharedState* shared;
    DWORD callLimit; // Zero means run until stop.
};

bool stopped(SharedState& shared) noexcept {
    return InterlockedCompareExchange(&shared.stop, 0, 0) != 0;
}

void fail(SharedState& shared, DWORD error) noexcept {
    if (error == ERROR_SUCCESS) error = ERROR_GEN_FAILURE;
    InterlockedCompareExchange(&shared.errorCode, static_cast<LONG>(error), ERROR_SUCCESS);
    InterlockedExchange(&shared.stop, 1);
}

DWORD WINAPI worker(void* argument) noexcept {
    const auto& context = *static_cast<const WorkerContext*>(argument);
    auto& shared = *context.shared;
    DWORD calls = 0;
    while (!stopped(shared)) {
        const int result = hx_fixture_site();
        if (result == 1) {
            InterlockedIncrement64(&shared.originalCalls);
        } else if (result == 2) {
            InterlockedIncrement64(&shared.modifiedCalls);
        } else {
            InterlockedIncrement64(&shared.badResults);
            InterlockedExchange(&shared.lastBadResult, result);
        }
        InterlockedIncrement64(&shared.totalCalls);
        if (result != 1 && result != 2) {
            fail(shared, ERROR_INVALID_DATA);
            return 1;
        }
        if (context.callLimit != 0 && ++calls == context.callLimit) break;
    }
    return 0;
}

// Diagnostic-only: when HX_FIXTURE_STEP_TRACE is set, record any single-step
// exception that reaches user dispatch (i.e. one the debugger did not claim and
// acknowledge). A handled owned watch hit is continued by the debugger and never
// reaches a vectored handler, so this captures exactly the escaping #DB.
LONG CALLBACK step_trace(EXCEPTION_POINTERS* info) noexcept {
    if (!info || !info->ExceptionRecord || info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP ||
        !info->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    wchar_t temp[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, temp);
    if (!length || length >= MAX_PATH) return EXCEPTION_CONTINUE_SEARCH;
    wchar_t path[MAX_PATH]{};
    if (swprintf_s(path, L"%shx_fixture_step_%lu.log", temp, GetCurrentProcessId()) < 0)
        return EXCEPTION_CONTINUE_SEARCH;
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return EXCEPTION_CONTINUE_SEARCH;
    const CONTEXT& c = *info->ContextRecord;
    char line[512]{};
    const int written = std::snprintf(line, sizeof(line),
        "tid=%lu addr=%p rip=%p dr0=%llx dr1=%llx dr2=%llx dr3=%llx dr6=%llx dr7=%llx flags=%llx inDebugger=%d\n",
        GetCurrentThreadId(), info->ExceptionRecord->ExceptionAddress, reinterpret_cast<void*>(c.Rip),
        static_cast<unsigned long long>(c.Dr0), static_cast<unsigned long long>(c.Dr1),
        static_cast<unsigned long long>(c.Dr2), static_cast<unsigned long long>(c.Dr3),
        static_cast<unsigned long long>(c.Dr6), static_cast<unsigned long long>(c.Dr7),
        static_cast<unsigned long long>(c.EFlags), IsDebuggerPresent() ? 1 : 0);
    DWORD wrote = 0;
    if (written > 0) WriteFile(file, line, static_cast<DWORD>(written), &wrote, nullptr);
    CloseHandle(file);
    return EXCEPTION_CONTINUE_SEARCH;
}

void join_worker(HANDLE thread, SharedState& shared) noexcept {
    // Never unmap shared state while an owned worker might still be running.
    for (;;) {
        const DWORD wait = WaitForSingleObject(thread, INFINITE);
        if (wait == WAIT_OBJECT_0) break;
        fail(shared, wait == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE);
        Sleep(1);
    }
    DWORD exitCode = 0;
    if (!GetExitCodeThread(thread, &exitCode)) {
        fail(shared, GetLastError());
    } else if (exitCode != 0) {
        fail(shared, ERROR_GEN_FAILURE);
    }
    if (!CloseHandle(thread)) fail(shared, GetLastError());
}
} // namespace

extern "C" __declspec(dllexport) __declspec(noinline) void hx_fixture_callee() noexcept {
    auto& shared = *gShared;
    InterlockedIncrement64(&shared.inCallee);
    while (InterlockedCompareExchange(&shared.holdCallee, 0, 0) != 0 && !stopped(shared)) {
        Sleep(1);
    }
    InterlockedDecrement64(&shared.inCallee);
}

int main(int argc, char** argv) {
    if (GetEnvironmentVariableW(L"HX_FIXTURE_STEP_TRACE", nullptr, 0) > 0)
        AddVectoredExceptionHandler(1, step_trace);
    if (argc != 2 || !argv || !argv[1]) {
        std::fputs("Usage: patch_fixture <mapping-name>\n", stderr);
        return 1;
    }
    size_t nameLength = 0;
    while (nameLength < MAX_PATH && argv[1][nameLength] != '\0') ++nameLength;
    if (nameLength == 0 || nameLength == MAX_PATH) {
        std::fputs("patch_fixture: mapping name must contain 1..259 bytes.\n", stderr);
        return 1;
    }

    HANDLE mapping = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, argv[1]);
    if (!mapping) {
        std::fprintf(stderr, "patch_fixture: OpenFileMapping failed (%lu).\n", GetLastError());
        return 1;
    }
    auto* shared = static_cast<SharedState*>(MapViewOfFile(
        mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(SharedState)));
    if (!shared) {
        std::fprintf(stderr, "patch_fixture: MapViewOfFile failed (%lu).\n", GetLastError());
        if (!CloseHandle(mapping)) {
            std::fprintf(stderr, "patch_fixture: CloseHandle failed (%lu).\n", GetLastError());
        }
        return 1;
    }

    const bool valid = shared->magic == hx::fixture::kMagic &&
                       shared->version == hx::fixture::kVersion &&
                       shared->size == sizeof(SharedState);
    int exitCode = 1;
    if (!valid) {
        std::fputs("patch_fixture: invalid mapping magic/version/size.\n", stderr);
    } else {
        gShared = shared;
        InterlockedExchange(&shared->ready, 0);
        InterlockedExchange(&shared->status, static_cast<LONG>(Status::Initializing));
        shared->processId = GetCurrentProcessId();
        shared->codeSite = reinterpret_cast<uintptr_t>(&hx_fixture_site);
        shared->calleeSite = reinterpret_cast<uintptr_t>(&hx_fixture_callee);
        shared->stateAddress = reinterpret_cast<uintptr_t>(shared);
        shared->leafCalleeSite = reinterpret_cast<uintptr_t>(&hx_fixture_leaf_poll);
        shared->dataDecoySite = reinterpret_cast<uintptr_t>(hx_fixture_data_decoy);

        WorkerContext persistent{shared, 0};
        WorkerContext churn{shared, kChurnCalls};
        HANDLE workers[kPersistentWorkers]{};
        DWORD launched = 0;
        for (; launched < kPersistentWorkers && !stopped(*shared); ++launched) {
            workers[launched] = CreateThread(nullptr, 0, worker, &persistent, 0, nullptr);
            if (!workers[launched]) {
                fail(*shared, GetLastError());
                break;
            }
            InterlockedIncrement64(&shared->threadsCreated);
        }
        if (launched == kPersistentWorkers && !stopped(*shared)) {
            InterlockedExchange(&shared->status, static_cast<LONG>(Status::Running));
            InterlockedExchange(&shared->ready, 1);
            while (!stopped(*shared)) {
                HANDLE thread = CreateThread(nullptr, 0, worker, &churn, 0, nullptr);
                if (!thread) {
                    fail(*shared, GetLastError());
                    break;
                }
                InterlockedIncrement64(&shared->threadsCreated);
                join_worker(thread, *shared);
                Sleep(1);
            }
        }

        InterlockedExchange(&shared->stop, 1);
        for (HANDLE thread : workers) {
            if (thread) join_worker(thread, *shared);
        }
        const bool failed = InterlockedCompareExchange(&shared->errorCode, 0, 0) != 0 ||
                            InterlockedCompareExchange64(&shared->badResults, 0, 0) != 0 ||
                            InterlockedCompareExchange64(&shared->leafInCallee, 0, 0) != 0;
        InterlockedExchange(&shared->status, static_cast<LONG>(failed ? Status::Failed : Status::Stopped));
        exitCode = failed ? 1 : 0;
        gShared = nullptr;
    }

    if (!CloseHandle(mapping)) {
        const DWORD error = GetLastError();
        if (valid) {
            fail(*shared, error);
            InterlockedExchange(&shared->status, static_cast<LONG>(Status::Failed));
        }
        std::fprintf(stderr, "patch_fixture: CloseHandle failed (%lu).\n", error);
        exitCode = 1;
    }
    if (!UnmapViewOfFile(shared)) {
        const DWORD error = GetLastError();
        if (valid) {
            fail(*shared, error);
            InterlockedExchange(&shared->status, static_cast<LONG>(Status::Failed));
        }
        std::fprintf(stderr, "patch_fixture: UnmapViewOfFile failed (%lu).\n", error);
        exitCode = 1;
    }
    return exitCode;
}
