#include "test_debugger_native.hpp"
#include "patch_fixture.hpp"
#include "../tool/backend.hpp"
#include "../tool/autoasm.hpp"

#include <tlhelp32.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {
using Check = std::function<void(bool, const std::string&)>;
using hx::DebugController;
using hx::DebugPhase;
using hx::DebugThreadView;
using hx::DebugWorkResult;
using hx::fixture::SharedState;

constexpr DWORD kTimeout = 5000;
constexpr std::array<unsigned char, 6> kSiteBytes{0xB8, 1, 0, 0, 0, 0xC3};

struct TestFailure {};

struct Report {
    const Check& check;
    size_t assertions = 0;
    size_t failures = 0;

    bool expect(bool value, const std::string& text) {
        ++assertions;
        failures += !value;
        check(value, "native-debugger: " + text);
        return value;
    }
    void require(bool value, const std::string& text) {
        if (!expect(value, text)) throw TestFailure{};
    }
};

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE handle) noexcept : value(handle) {}
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    bool close() noexcept {
        if (!value || value == INVALID_HANDLE_VALUE) { value = nullptr; return true; }
        if (!CloseHandle(value)) return false;
        value = nullptr;
        return true;
    }
};

template<class Predicate>
bool await(Predicate&& predicate, DWORD milliseconds = kTimeout) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    do {
        if (predicate()) return true;
        Sleep(2);
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}

LONG load(volatile LONG& value) noexcept { return InterlockedCompareExchange(&value, 0, 0); }
LONG64 load(volatile LONG64& value) noexcept { return InterlockedCompareExchange64(&value, 0, 0); }

std::string win_error(const char* operation) {
    return std::string(operation) + " failed (Win32 " + std::to_string(GetLastError()) + ")";
}

struct Fixture {
    Handle mapping;
    Handle process;
    Handle primary;
    SharedState* shared = nullptr;
    DWORD pid = 0;
    DWORD primaryTID = 0;
    bool terminated = false;

    ~Fixture() {
        if (process.value && WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT) {
            request_stop();
            if (WaitForSingleObject(process.value, kTimeout) != WAIT_OBJECT_0) terminate();
        }
        close();
    }

    bool alive() const noexcept {
        return process.value && WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT;
    }
    void request_stop() noexcept {
        if (shared) {
            InterlockedExchange(&shared->holdCallee, 0);
            InterlockedExchange(&shared->stop, 1);
        }
    }
    bool terminate() noexcept {
        // This held handle came only from this fixture's CreateProcess.
        if (!alive()) return true;
        terminated = true;
        return TerminateProcess(process.value, 1) != FALSE;
    }
    uintptr_t address(size_t offset) const noexcept { return shared->stateAddress + offset; }

    bool start(const std::wstring& executable, std::string& error) {
        static std::atomic<uint64_t> sequence{0};
        const std::wstring name = L"Local\\hexforge_debug_native_" + std::to_wstring(GetCurrentProcessId()) +
            L"_" + std::to_wstring(GetTickCount64()) + L"_" + std::to_wstring(++sequence);
        // Both ordinary FILE_MAP_READ|WRITE views remain NX. The section maximum
        // permits Target's real temporary-RWX/A2 transaction on this data field.
        mapping.value = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE, 0,
                                           static_cast<DWORD>(sizeof(SharedState)), name.c_str());
        const DWORD mappingError = GetLastError();
        if (!mapping.value || mappingError == ERROR_ALREADY_EXISTS) {
            error = "create unique fixture mapping failed (Win32 " + std::to_string(mappingError) + ")";
            return false;
        }
        shared = static_cast<SharedState*>(MapViewOfFile(mapping.value, FILE_MAP_READ | FILE_MAP_WRITE,
                                                        0, 0, sizeof(SharedState)));
        if (!shared) { error = win_error("MapViewOfFile"); return false; }
        std::memset(shared, 0, sizeof(*shared));
        shared->magic = hx::fixture::kMagic;
        shared->version = hx::fixture::kVersion;
        shared->size = static_cast<DWORD>(sizeof(*shared));
        std::wstring command = L"\"" + executable + L"\" \"" + name + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) {
            error = win_error("CreateProcessW");
            return false;
        }
        process.value = child.hProcess;
        primary.value = child.hThread;
        pid = child.dwProcessId;
        primaryTID = child.dwThreadId;
        if (!await([&] { return !alive() || load(shared->ready) != 0; }) || !alive() ||
            load(shared->ready) != 1 || shared->processId != pid || !shared->codeSite ||
            !shared->calleeSite || !shared->stateAddress ||
            shared->stateAddress > UINTPTR_MAX - sizeof(SharedState)) {
            error = "running fixture did not publish its exact mapping/addresses before the deadline";
            return false;
        }
        std::array<unsigned char, 6> site{};
        SIZE_T read = 0;
        if (!ReadProcessMemory(process.value, reinterpret_cast<void*>(shared->codeSite), site.data(),
                               site.size(), &read) || read != site.size() || site != kSiteBytes) {
            error = "fixture published something other than the ordinary six-byte MASM function";
            return false;
        }
        return progress();
    }

    bool progress() const {
        if (!shared || !alive()) return false;
        const LONG64 calls = load(shared->totalCalls);
        const LONG64 threads = load(shared->threadsCreated);
        return await([&] {
            return !alive() || (load(shared->totalCalls) >= calls + 1000 &&
                                load(shared->threadsCreated) >= threads + 3);
        }) && alive() && load(shared->badResults) == 0 && load(shared->modifiedCalls) == 0 &&
            load(shared->errorCode) == 0 && load(shared->originalCalls) > 0;
    }

    std::string diagnostic() const {
        DWORD exitCode = 0;
        const DWORD wait = process.value ? WaitForSingleObject(process.value, 0) : WAIT_FAILED;
        const bool exitKnown = process.value && GetExitCodeProcess(process.value, &exitCode);
        std::string text = "wait=" + std::to_string(wait) + " exit=" +
            (exitKnown ? std::to_string(exitCode) : "unknown") + " terminated=" + std::to_string(terminated);
        if (shared) text += " status=" + std::to_string(load(shared->status)) +
            " error=" + std::to_string(load(shared->errorCode)) + " badResult=" + std::to_string(load(shared->lastBadResult)) +
            " original=" + std::to_string(load(shared->originalCalls)) + " modified=" + std::to_string(load(shared->modifiedCalls)) +
            " bad=" + std::to_string(load(shared->badResults)) + " total=" + std::to_string(load(shared->totalCalls)) +
            " churn=" + std::to_string(load(shared->threadsCreated)) + " inCallee=" + std::to_string(load(shared->inCallee));
        return text;
    }

    bool finish() {
        request_stop();
        if (!process.value || WaitForSingleObject(process.value, kTimeout) != WAIT_OBJECT_0) {
            terminate();
            if (process.value) WaitForSingleObject(process.value, kTimeout);
            return false;
        }
        DWORD code = 1;
        return GetExitCodeProcess(process.value, &code) && code == 0 && !terminated &&
            load(shared->status) == static_cast<LONG>(hx::fixture::Status::Stopped) &&
            load(shared->originalCalls) == load(shared->totalCalls) && load(shared->originalCalls) > 0 &&
            load(shared->modifiedCalls) == 0 && load(shared->badResults) == 0 &&
            load(shared->errorCode) == 0 && load(shared->lastBadResult) == 0 && load(shared->inCallee) == 0;
    }

    bool close() noexcept {
        bool okay = primary.close();
        okay = process.close() && okay;
        if (shared) {
            if (UnmapViewOfFile(shared)) shared = nullptr;
            else okay = false;
        }
        return mapping.close() && okay;
    }
};

enum class Op : size_t {
    Attach, Detach, Kill, Break, Wait, Continue, Snapshot, Open, PID, TID,
    ThreadWait, Suspend, Resume, Get, Set, Close, OpaqueRelease, Count
};
constexpr size_t op_index(Op operation) { return static_cast<size_t>(operation); }
struct HeldWorker;

// Only selected failures are injected. Every successful callback delegates to
// the immutable native table with its own original context and real OS effects.
struct NativeBridge : std::enable_shared_from_this<NativeBridge> {
    enum class Kind { Thread, File };
    struct Owned {
        HANDLE handle = nullptr;
        Kind kind = Kind::Thread;
        DWORD tid = 0;
        size_t increments = 0;
        bool exited = false;
        bool armed = false;
        CONTEXT latestContext{};
    };
    struct State {
        std::array<size_t, op_index(Op::Count)> calls{};
        std::array<size_t, op_index(Op::Count)> successes{};
        DEBUG_EVENT event{};
        DEBUG_EVENT failedEvent{};
        DWORD failedContinueStatus = 0;
        DWORD worker = 0;
        size_t handles = 0;
        size_t suspensions = 0;
        size_t faultCalls = 0;
        size_t exitCancelled = 0;
        bool attached = false;
        bool eventHeld = false;
        bool continueFailed = false;
        bool continuedExactFailure = false;
        bool wrongAffinity = false;
        bool wrongOwnership = false;
        bool wrongEvent = false;
        bool overResume = false;
        HANDLE failedClose = nullptr;
        bool closedExactFailure = false;
        DWORD breakError = ERROR_SUCCESS;
        size_t forwardedSteps = 0;
        DEBUG_EVENT forwardedStep{};
        CONTEXT lastStepContext{};
        CONTEXT forwardedStepContext{};
        DEBUG_EVENT firstForwardedStep{};
        CONTEXT firstForwardedStepContext{};
        size_t stepEvents = 0;
        size_t disarms = 0;
        size_t disarmedPendingSteps = 0;
        size_t disarmedTrapFlags = 0;
        DWORD lastDisarmedFlags = 0;
        DWORD64 lastDisarmedDr6 = 0;
        size_t detachContextChanges = 0;
        DWORD detachChangedTID = 0;
        CONTEXT beforeDetach{}, afterDetach{};
        size_t activeDr0AtDetach = 0;
        DWORD activeDr0TID = 0;
        std::array<size_t, 4> previousSuspendCounts{};
    };

    explicit NativeBridge(DWORD child) : pid(child), original(std::make_shared<const hx::DebugOps>(hx::DebugOps::win32())) {
        if (!original->native || !original->owned_handles || !original->release_owned_handles)
            throw std::runtime_error("win32 DebugOps must expose its real opaque handle-debt callbacks");
    }
    const DWORD pid;
    const std::shared_ptr<const hx::DebugOps> original;
    // If a watch cannot release, its immutable Ops context durably retains the
    // parent's held-thread owner too; scope unwinding must not resume it early.
    std::shared_ptr<HeldWorker> heldOwner;
    mutable std::mutex mutex;
    State state;
    std::array<Owned, 1024> owned{};
    Op fault = Op::Count;
    bool persistent = false;
    DWORD faultTID = 0;
    bool fileClose = false;

    void arm(Op operation, bool repeat, DWORD tid = 0, bool file = false) {
        std::lock_guard lock(mutex);
        fault = operation;
        persistent = repeat;
        faultTID = tid;
        fileClose = file;
    }
    void clear() {
        std::lock_guard lock(mutex);
        fault = Op::Count;
    }
    Owned* find(HANDLE handle) noexcept {
        for (auto& item : owned) if (item.handle == handle && handle) return &item;
        return nullptr;
    }
    void adopt(HANDLE handle, Kind kind, DWORD tid = 0) noexcept {
        if (!handle || handle == INVALID_HANDLE_VALUE) return;
        std::lock_guard lock(mutex);
        if (find(handle)) { state.wrongOwnership = true; return; }
        for (auto& item : owned) if (!item.handle) {
            item = Owned{handle, kind, tid};
            return;
        }
        state.wrongOwnership = true;
    }
    bool enter(Op operation, HANDLE handle = nullptr) noexcept {
        bool blocked = false;
        {
            std::lock_guard lock(mutex);
            const DWORD worker = GetCurrentThreadId();
            if (!state.worker) state.worker = worker;
            else if (state.worker != worker) {
                // A bounded churn retry releases the failed reservation and takes
                // a fresh one, which legitimately starts a new affine worker. That
                // is permitted only across a fully released window (no handle, no
                // suspension, no held event); any other worker change is a bug.
                bool anyHandle = false;
                size_t increments = 0;
                for (const auto& item : owned) {
                    if (!item.handle) continue;
                    anyHandle = true;
                    increments += item.increments;
                }
                if (!state.attached && !state.eventHeld && !anyHandle && !increments) state.worker = worker;
                else state.wrongAffinity = true;
            }
            ++state.calls[op_index(operation)];
            auto* item = find(handle);
            bool selected = !faultTID || (item && item->tid == faultTID);
            if (operation == Op::Close) selected = selected && item && (fileClose == (item->kind == Kind::File));
            if (operation == fault && selected) {
                ++state.faultCalls;
                blocked = true;
                if (operation == Op::Close) state.failedClose = handle;
                if (!persistent) fault = Op::Count;
            }
        }
        if (blocked) SetLastError(ERROR_ACCESS_DENIED);
        return blocked;
    }
    bool valid_thread(HANDLE handle) noexcept {
        std::lock_guard lock(mutex);
        auto* item = find(handle);
        if (item && item->kind == Kind::Thread) return true;
        state.wrongOwnership = true;
        SetLastError(ERROR_INVALID_HANDLE);
        return false;
    }
    State snapshot() const {
        std::lock_guard lock(mutex);
        State copy = state;
        for (const auto& item : owned) if (item.handle) {
            ++copy.handles;
            copy.suspensions += item.increments;
        }
        return copy;
    }
    bool balanced() const {
        const auto copy = snapshot();
        return !copy.handles && !copy.suspensions && !copy.attached && !copy.eventHeld &&
            !copy.wrongAffinity && !copy.wrongOwnership && !copy.wrongEvent && !copy.overResume &&
            copy.successes[op_index(Op::Suspend)] == copy.successes[op_index(Op::Resume)] + copy.exitCancelled &&
            original->owned_handles(original->context.get()) == 0;
    }
    std::string diagnostic() const {
        const auto value = snapshot();
        std::string remaining;
        {
            std::lock_guard lock(mutex);
            for (const auto& item : owned) if (item.handle) {
                remaining += " [tid=" + std::to_string(item.tid) + " increments=" + std::to_string(item.increments) +
                    " armed=" + std::to_string(item.armed) + " exited=" + std::to_string(item.exited) + "]";
            }
        }
        return "handles=" + std::to_string(value.handles) + " suspensions=" + std::to_string(value.suspensions) +
            " attached=" + std::to_string(value.attached) + " event=" + std::to_string(value.eventHeld) +
            " affinity=" + std::to_string(value.wrongAffinity) + " ownership=" + std::to_string(value.wrongOwnership) +
            " wrongEvent=" + std::to_string(value.wrongEvent) + " overResume=" + std::to_string(value.overResume) +
            " increments=" + std::to_string(value.successes[op_index(Op::Suspend)]) +
            " resumes=" + std::to_string(value.successes[op_index(Op::Resume)]) + " exitCancelled=" + std::to_string(value.exitCancelled) +
            " opaque=" + std::to_string(original->owned_handles(original->context.get())) +
            " forwardedSteps=" + std::to_string(value.forwardedSteps) +
            " forwardedTID=" + std::to_string(value.forwardedStep.dwThreadId) +
            " chance=" + std::to_string(value.forwardedStep.u.Exception.dwFirstChance) +
            " dr0=" + std::to_string(value.forwardedStepContext.Dr0) +
            " dr6=" + std::to_string(value.forwardedStepContext.Dr6) +
            " dr7=" + std::to_string(value.forwardedStepContext.Dr7) +
            " firstForwardedChance=" + std::to_string(value.firstForwardedStep.u.Exception.dwFirstChance) +
            " firstForwardedFlags=" + std::to_string(value.firstForwardedStepContext.EFlags) +
            " firstForwardedDr6=" + std::to_string(value.firstForwardedStepContext.Dr6) +
            " firstForwardedDr7=" + std::to_string(value.firstForwardedStepContext.Dr7) +
            " stepEvents=" + std::to_string(value.stepEvents) + " disarms=" + std::to_string(value.disarms) +
            " pendingAtDisarm=" + std::to_string(value.disarmedPendingSteps) + " tfAtDisarm=" + std::to_string(value.disarmedTrapFlags) +
            " flags=" + std::to_string(value.lastDisarmedFlags) + " restoreDr6=" + std::to_string(value.lastDisarmedDr6) +
            " detachChanges=" + std::to_string(value.detachContextChanges) + " detachTID=" + std::to_string(value.detachChangedTID) +
            " detachDr6=" + std::to_string(value.beforeDetach.Dr6) + "/" + std::to_string(value.afterDetach.Dr6) +
            " detachDr7=" + std::to_string(value.beforeDetach.Dr7) + "/" + std::to_string(value.afterDetach.Dr7) +
            " activeDr0AtDetach=" + std::to_string(value.activeDr0AtDetach) + " activeDr0TID=" + std::to_string(value.activeDr0TID) +
            " priorCounts=" + std::to_string(value.previousSuspendCounts[0]) + "/" + std::to_string(value.previousSuspendCounts[1]) +
            "/" + std::to_string(value.previousSuspendCounts[2]) + "/" + std::to_string(value.previousSuspendCounts[3]) + remaining;
    }
    void next_worker() {
        if (!balanced()) throw std::runtime_error("cannot reuse a native bridge with unresolved old ownership");
        std::lock_guard lock(mutex);
        state.worker = 0;
    }

    hx::TargetOps target_ops() {
        auto ops = hx::DebugOps{};
        ops.context = shared_from_this();
        ops.native = false; // Opaque adapter context, not NativeDebugState.
        ops.kernel = original->kernel; // These ops do drive the real debug API.
        ops.attach = [](void* context, DWORD process) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Attach);
            if (process != b.pid) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
            const BOOL result = b.original->attach(b.original->context.get(), process);
            if (result) { std::lock_guard lock(b.mutex); b.state.attached = true; ++b.state.successes[op_index(Op::Attach)]; }
            return result;
        };
        ops.detach = [](void* context, DWORD process) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            if (b.enter(Op::Detach)) return FALSE;
            if (process != b.pid) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
            {
                std::lock_guard lock(b.mutex);
                for (const auto& item : b.owned) if (item.handle && item.kind == Kind::Thread && item.increments && !item.exited) {
                    if (item.latestContext.Dr7 & 3) {
                        ++b.state.activeDr0AtDetach;
                        b.state.activeDr0TID = item.tid;
                    }
                }
            }
            const BOOL result = b.original->detach(b.original->context.get(), process);
            if (result) {
                std::lock_guard lock(b.mutex);
                b.state.attached = false;
                ++b.state.successes[op_index(Op::Detach)];
                for (const auto& item : b.owned) if (item.handle && item.kind == Kind::Thread && item.increments && !item.exited) {
                    CONTEXT observed{};
                    observed.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    if (b.original->get_context(b.original->context.get(), item.handle, &observed) &&
                        (observed.Dr0 != item.latestContext.Dr0 || observed.Dr1 != item.latestContext.Dr1 ||
                         observed.Dr2 != item.latestContext.Dr2 || observed.Dr3 != item.latestContext.Dr3 ||
                         observed.Dr6 != item.latestContext.Dr6 || observed.Dr7 != item.latestContext.Dr7)) {
                        ++b.state.detachContextChanges;
                        b.state.detachChangedTID = item.tid;
                        b.state.beforeDetach = item.latestContext;
                        b.state.afterDetach = observed;
                    }
                }
            }
            return result;
        };
        ops.kill_on_exit = [](void* context, BOOL value) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            if (b.enter(Op::Kill)) return FALSE;
            const BOOL result = b.original->kill_on_exit(b.original->context.get(), value);
            if (result) { std::lock_guard lock(b.mutex); ++b.state.successes[op_index(Op::Kill)]; }
            return result;
        };
        ops.break_process = [](void* context, HANDLE process) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Break);
            if (GetProcessId(process) != b.pid) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
            const BOOL result = b.original->break_process(b.original->context.get(), process);
            if (!result) {
                const DWORD error = b.original->last_error(b.original->context.get());
                { std::lock_guard lock(b.mutex); b.state.breakError = error; }
                SetLastError(error);
            }
            return result;
        };
        ops.wait_event = [](void* context, DEBUG_EVENT* event, DWORD timeout) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Wait);
            const BOOL result = b.original->wait_event(b.original->context.get(), event, timeout);
            if (result) {
                {
                    std::lock_guard lock(b.mutex);
                    if (b.state.eventHeld || event->dwProcessId != b.pid) b.state.wrongEvent = true;
                    b.state.event = *event;
                    b.state.eventHeld = true;
                    b.state.lastStepContext = {};
                    if (event->dwDebugEventCode == EXCEPTION_DEBUG_EVENT &&
                        event->u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP) ++b.state.stepEvents;
                }
                const HANDLE file = event->dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT ? event->u.CreateProcessInfo.hFile :
                                    event->dwDebugEventCode == LOAD_DLL_DEBUG_EVENT ? event->u.LoadDll.hFile : nullptr;
                b.adopt(file, Kind::File);
            }
            return result;
        };
        ops.continue_event = [](void* context, DWORD process, DWORD thread, DWORD disposition) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            const bool blocked = b.enter(Op::Continue);
            {
                std::lock_guard lock(b.mutex);
                if (!b.state.eventHeld || process != b.state.event.dwProcessId || thread != b.state.event.dwThreadId)
                    b.state.wrongEvent = true;
                if (b.state.continueFailed && (std::memcmp(&b.state.event, &b.state.failedEvent, sizeof(DEBUG_EVENT)) != 0 ||
                                                disposition != b.state.failedContinueStatus)) b.state.wrongEvent = true;
                if (!blocked && b.state.event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT &&
                    b.state.event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP &&
                     disposition == DBG_EXCEPTION_NOT_HANDLED) {
                    if (!b.state.forwardedSteps) {
                        b.state.firstForwardedStep = b.state.event;
                        b.state.firstForwardedStepContext = b.state.lastStepContext;
                    }
                    ++b.state.forwardedSteps;
                    b.state.forwardedStep = b.state.event;
                    b.state.forwardedStepContext = b.state.lastStepContext;
                }
                if (blocked) {
                    b.state.continueFailed = true;
                    b.state.failedEvent = b.state.event;
                    b.state.failedContinueStatus = disposition;
                }
            }
            if (blocked) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
            const BOOL result = b.original->continue_event(b.original->context.get(), process, thread, disposition);
            if (result) {
                std::lock_guard lock(b.mutex);
                b.state.continuedExactFailure = b.state.continuedExactFailure || b.state.continueFailed;
                b.state.continueFailed = false;
                if (b.state.event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) b.state.attached = false;
                b.state.eventHeld = false;
                ++b.state.successes[op_index(Op::Continue)];
            }
            return result;
        };
        ops.snapshot_threads = [](void* context, DWORD process, std::vector<DWORD>& tids) {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Snapshot);
            if (process != b.pid) { SetLastError(ERROR_INVALID_PARAMETER); return false; }
            return b.original->snapshot_threads(b.original->context.get(), process, tids);
        };
        ops.open_thread = [](void* context, DWORD tid) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Open);
            HANDLE thread = b.original->open_thread(b.original->context.get(), tid);
            if (thread && thread != INVALID_HANDLE_VALUE) {
                if (b.original->thread_pid(b.original->context.get(), thread) != b.pid ||
                    b.original->thread_id(b.original->context.get(), thread) != tid) {
                    { std::lock_guard lock(b.mutex); b.state.wrongOwnership = true; }
                    b.original->close_handle(b.original->context.get(), thread);
                    SetLastError(ERROR_INVALID_HANDLE);
                    return HANDLE{nullptr};
                }
                b.adopt(thread, Kind::Thread, tid);
            }
            return thread;
        };
        ops.thread_pid = [](void* context, HANDLE thread) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::PID);
            return b.valid_thread(thread) ? b.original->thread_pid(b.original->context.get(), thread) : DWORD{0};
        };
        ops.thread_id = [](void* context, HANDLE thread) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::TID);
            return b.valid_thread(thread) ? b.original->thread_id(b.original->context.get(), thread) : DWORD{0};
        };
        ops.wait_thread = [](void* context, HANDLE thread) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::ThreadWait);
            if (!b.valid_thread(thread)) return DWORD{WAIT_FAILED};
            const DWORD result = b.original->wait_thread(b.original->context.get(), thread);
            if (result == WAIT_OBJECT_0) {
                std::lock_guard lock(b.mutex);
                auto* item = b.find(thread);
                item->exited = true;
                b.state.exitCancelled += item->increments;
                item->increments = 0;
            }
            return result;
        };
        ops.thread_exit_code = [](void* context, HANDLE thread, DWORD* code) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            if (!b.valid_thread(thread)) return FALSE;
            return b.original->thread_exit_code(b.original->context.get(), thread, code);
        };
        ops.suspend_thread = [](void* context, HANDLE thread) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Suspend);
            if (!b.valid_thread(thread)) return DWORD(-1);
            const DWORD result = b.original->suspend_thread(b.original->context.get(), thread);
            if (result != DWORD(-1)) {
                std::lock_guard lock(b.mutex);
                ++b.find(thread)->increments;
                ++b.state.successes[op_index(Op::Suspend)];
                ++b.state.previousSuspendCounts[std::min<size_t>(result, 3)];
            }
            return result;
        };
        ops.resume_thread = [](void* context, HANDLE thread) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            if (b.enter(Op::Resume, thread)) return DWORD(-1);
            if (!b.valid_thread(thread)) return DWORD(-1);
            {
                std::lock_guard lock(b.mutex);
                if (!b.find(thread)->increments) {
                    b.state.overResume = true;
                    SetLastError(ERROR_INVALID_STATE);
                    return DWORD(-1);
                }
            }
            const DWORD result = b.original->resume_thread(b.original->context.get(), thread);
            if (result != DWORD(-1)) {
                std::lock_guard lock(b.mutex);
                if (!result) b.state.overResume = true;
                --b.find(thread)->increments;
                ++b.state.successes[op_index(Op::Resume)];
            }
            return result;
        };
        ops.get_context = [](void* context, HANDLE thread, CONTEXT* registers) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Get);
            if (!b.valid_thread(thread)) return FALSE;
            {
                std::lock_guard lock(b.mutex);
                if (!b.state.eventHeld && !b.find(thread)->increments) b.state.wrongOwnership = true;
            }
            const BOOL result = b.original->get_context(b.original->context.get(), thread, registers);
            if (result) {
                std::lock_guard lock(b.mutex);
                if (b.state.eventHeld && b.state.event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT &&
                    b.state.event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP &&
                    b.find(thread)->tid == b.state.event.dwThreadId) b.state.lastStepContext = *registers;
                b.find(thread)->latestContext = *registers;
            }
            return result;
        };
        ops.set_context = [](void* context, HANDLE thread, const CONTEXT* registers) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::Set);
            if (!b.valid_thread(thread)) return FALSE;
            {
                std::lock_guard lock(b.mutex);
                if (!b.state.eventHeld && !b.find(thread)->increments) b.state.wrongOwnership = true;
            }
            const BOOL result = b.original->set_context(b.original->context.get(), thread, registers);
            if (result) {
                std::lock_guard lock(b.mutex);
                auto* owned = b.find(thread);
                const bool armed = (registers->Dr7 & 3) == 1;
                if (owned->armed && !armed) {
                    ++b.state.disarms;
                    b.state.disarmedPendingSteps += (owned->latestContext.Dr6 & 1) != 0;
                    b.state.disarmedTrapFlags += (owned->latestContext.EFlags & 0x100) != 0;
                    b.state.lastDisarmedFlags = owned->latestContext.EFlags;
                    b.state.lastDisarmedDr6 = owned->latestContext.Dr6;
                }
                owned->armed = armed;
            }
            return result;
        };
        ops.close_handle = [](void* context, HANDLE handle) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            if (b.enter(Op::Close, handle)) return FALSE;
            {
                std::lock_guard lock(b.mutex);
                auto* item = b.find(handle);
                if (!item || item->increments) {
                    // Event process/thread handles are system-managed, not adopted.
                    b.state.wrongOwnership = true;
                    SetLastError(ERROR_INVALID_HANDLE);
                    return FALSE;
                }
            }
            const BOOL result = b.original->close_handle(b.original->context.get(), handle);
            if (result) {
                std::lock_guard lock(b.mutex);
                b.state.closedExactFailure = b.state.closedExactFailure || b.state.failedClose == handle;
                *b.find(handle) = Owned{};
                ++b.state.successes[op_index(Op::Close)];
            }
            return result;
        };
        ops.last_error = [](void* context) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            return b.original->last_error(b.original->context.get());
        };
        ops.owned_handles = [](void* context) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            return b.original->owned_handles(b.original->context.get());
        };
        ops.release_owned_handles = [](void* context) noexcept {
            auto& b = *static_cast<NativeBridge*>(context);
            b.enter(Op::OpaqueRelease);
            return b.original->release_owned_handles(b.original->context.get());
        };
        // The pre-attach debug-register baseline is a balanced, self-contained
        // suspend/read/resume over transient handles; it must reach the native
        // table rather than be null through this fault-injection wrapper.
        ops.baseline_registers = [](void* context, DWORD process,
                                    std::vector<hx::DebugRegisterBaseline>& out, std::string& error) {
            auto& b = *static_cast<NativeBridge*>(context);
            if (!b.original->baseline_registers) { error = "native baseline unavailable"; return false; }
            return b.original->baseline_registers(b.original->context.get(), process, out, error);
        };
        auto target = hx::TargetOps::win32();
        if (target.context) throw std::runtime_error("native memory operations must stay in the null native realm");
        target.debugger = std::make_shared<const hx::DebugOps>(std::move(ops));
        return target;
    }
};

bool same_dr(const CONTEXT& left, const CONTEXT& right) noexcept {
    return left.Dr0 == right.Dr0 && left.Dr1 == right.Dr1 && left.Dr2 == right.Dr2 &&
        left.Dr3 == right.Dr3 && left.Dr6 == right.Dr6 && left.Dr7 == right.Dr7;
}

Handle stable_worker(const Fixture& fixture) {
    using QueryStart = LONG (NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
    const auto queryStart = reinterpret_cast<QueryStart>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                                       "NtQueryInformationThread"));
    MEMORY_BASIC_INFORMATION image{};
    if (!queryStart || VirtualQueryEx(fixture.process.value, reinterpret_cast<void*>(fixture.shared->codeSite),
                                     &image, sizeof(image)) != sizeof(image)) return Handle{};
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (!snapshot.value || snapshot.value == INVALID_HANDLE_VALUE) return Handle{};
    std::vector<DWORD> candidates;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot.value, &entry)) do {
        if (entry.th32OwnerProcessID == fixture.pid && entry.th32ThreadID != fixture.primaryTID)
            candidates.push_back(entry.th32ThreadID);
        entry.dwSize = sizeof(entry);
    } while (Thread32Next(snapshot.value, &entry));
    if (GetLastError() != ERROR_NO_MORE_FILES || !snapshot.close()) return Handle{};
    for (DWORD tid : candidates) {
        Handle thread(OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME |
                                 THREAD_QUERY_INFORMATION | SYNCHRONIZE, FALSE, tid));
        if (!thread.value || GetProcessIdOfThread(thread.value) != fixture.pid || GetThreadId(thread.value) != tid)
            continue;
        void* start = nullptr;
        MEMORY_BASIC_INFORMATION routine{};
        // Loader/Tpp workers also persist through churn; only fixture-image
        // Win32 start addresses can be its continuously calling workers.
        if (queryStart(thread.value, 9, &start, static_cast<ULONG>(sizeof(start)), nullptr) < 0 || !start ||
            VirtualQueryEx(fixture.process.value, start, &routine, sizeof(routine)) != sizeof(routine) ||
            routine.Type != MEM_IMAGE || routine.AllocationBase != image.AllocationBase) continue;
        const LONG64 before = load(fixture.shared->threadsCreated);
        // One finite churn thread cannot survive three serial create/join cycles.
        const bool advanced = await([&] {
            return !fixture.alive() || WaitForSingleObject(thread.value, 0) != WAIT_TIMEOUT ||
                load(fixture.shared->threadsCreated) >= before + 3;
        });
        if (advanced && fixture.alive() && WaitForSingleObject(thread.value, 0) == WAIT_TIMEOUT &&
            load(fixture.shared->threadsCreated) >= before + 3) return thread;
    }
    return Handle{};
}

struct HeldWorker {
    explicit HeldWorker(Handle value) : thread(std::move(value)) {}
    Handle thread;
    CONTEXT baseline{};
    CONTEXT expected{};
    DWORD tid = 0;
    DWORD previous = 0;
    bool increment = false;
    bool introduced = false;
    const char* problem = "no admissible stable fixture worker";
    DWORD errorCode = 0;

    ~HeldWorker() { release(); }
    bool prepare(const Fixture& fixture) {
        if (!thread.value || GetProcessIdOfThread(thread.value) != fixture.pid) { errorCode = GetLastError(); return false; }
        tid = GetThreadId(thread.value);
        if (!tid || tid == fixture.primaryTID) { problem = "stable worker identity"; return false; }
        problem = "parent SuspendThread";
        previous = SuspendThread(thread.value);
        if (previous == DWORD(-1)) { errorCode = GetLastError(); return false; }
        increment = true;
        if (previous != 0) { problem = "unexpected preexisting parent count"; errorCode = previous; return false; }
        problem = "full parent-held context or preexisting enabled debug registers";
        baseline.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
        if (!GetThreadContext(thread.value, &baseline) || !baseline.Rip || !baseline.Rsp || (baseline.Dr7 & 0xff))
            { errorCode = GetLastError(); return false; }
        // A fixture-started worker can be inside ntdll's yield stub when held.
        // Its verified start identity, not its sampled RIP module, proves role.
        MEMORY_BASIC_INFORMATION instruction{};
        if (VirtualQueryEx(fixture.process.value, reinterpret_cast<void*>(baseline.Rip), &instruction, sizeof(instruction)) != sizeof(instruction) ||
            instruction.State != MEM_COMMIT || instruction.Type != MEM_IMAGE) { problem = "parent-held instruction mapping"; errorCode = GetLastError(); return false; }
        CONTEXT seeded = baseline;
        seeded.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        seeded.Dr0 = fixture.address(offsetof(SharedState, originalCalls));
        seeded.Dr1 = fixture.address(offsetof(SharedState, modifiedCalls));
        seeded.Dr2 = fixture.address(offsetof(SharedState, badResults));
        seeded.Dr3 = fixture.address(offsetof(SharedState, threadsCreated));
        // Windows can normalize all inactive DR addresses when DebugActive is
        // zero. Enable only the parent's DR1 on its still-suspended worker; it
        // cannot fire, and release restores the baseline before our Resume.
        seeded.Dr7 = (seeded.Dr7 & ~(DWORD64(0xF) << 20)) | (DWORD64(1) << 2) | (DWORD64(1) << 20);
        introduced = true; // A failed Set may have effects; retain the baseline first.
        expected.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        problem = "exact parent debug-register seed/readback";
        bool seededCorrectly = SetThreadContext(thread.value, &seeded) && GetThreadContext(thread.value, &expected) &&
            expected.Dr0 == seeded.Dr0 && expected.Dr1 == seeded.Dr1 && expected.Dr2 == seeded.Dr2 &&
            expected.Dr3 == seeded.Dr3 && (expected.Dr7 & 0xff) == (DWORD64(1) << 2);
        if (!seededCorrectly) errorCode = GetLastError();
        return seededCorrectly;
    }
    bool restored() const {
        CONTEXT observed{};
        observed.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        return increment && WaitForSingleObject(thread.value, 0) == WAIT_TIMEOUT &&
            GetThreadContext(thread.value, &observed) && same_dr(observed, expected);
    }
    std::string diagnostic() const {
        CONTEXT observed{};
        observed.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        const bool captured = increment && GetThreadContext(thread.value, &observed);
        DWORD exitCode = 0;
        const DWORD wait = WaitForSingleObject(thread.value, 0);
        const bool gotExit = GetExitCodeThread(thread.value, &exitCode) != FALSE;
        return "parentContext=" + std::to_string(captured) + " wait=" + std::to_string(wait) + " exitOk=" +
            std::to_string(gotExit) + " exit=" + std::to_string(exitCode) +
            " lastErr=" + std::to_string(captured ? 0 : GetLastError()) +
            " dr0=" + std::to_string(expected.Dr0) + "/" + std::to_string(observed.Dr0) +
            " dr1=" + std::to_string(expected.Dr1) + "/" + std::to_string(observed.Dr1) +
            " dr2=" + std::to_string(expected.Dr2) + "/" + std::to_string(observed.Dr2) +
            " dr3=" + std::to_string(expected.Dr3) + "/" + std::to_string(observed.Dr3) +
            " dr6=" + std::to_string(expected.Dr6) + "/" + std::to_string(observed.Dr6) +
            " dr7=" + std::to_string(expected.Dr7) + "/" + std::to_string(observed.Dr7);
    }
    bool release() noexcept {
        if (!increment) return thread.close();
        if (WaitForSingleObject(thread.value, 0) == WAIT_OBJECT_0) {
            increment = false;
            introduced = false;
            return thread.close();
        }
        if (introduced) {
            CONTEXT registers = baseline, observed{};
            registers.ContextFlags = observed.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (!SetThreadContext(thread.value, &registers) || !GetThreadContext(thread.value, &observed) ||
                !same_dr(registers, observed)) return false;
            introduced = false;
        }
        const DWORD count = ResumeThread(thread.value);
        if (count == DWORD(-1)) return false;
        increment = false;
        const bool balanced = count == previous + 1 && previous == 0;
        return thread.close() && balanced;
    }
};

struct NativeCase {
    explicit NativeCase(std::shared_ptr<Fixture> child) : fixture(std::move(child)) {}
    struct TargetOwner { std::shared_ptr<hx::Target> target; uint64_t session = 0; };
    struct ControllerOwner {
        std::shared_ptr<DebugController> controller;
        uint64_t id = 0;
        Handle worker;
    };
    struct Allocation { std::shared_ptr<hx::Target> target; uintptr_t address = 0; };
    std::shared_ptr<Fixture> fixture;
    std::vector<TargetOwner> targets;
    std::vector<ControllerOwner> controllers;
    std::vector<std::shared_ptr<NativeBridge>> bridges;
    std::vector<Allocation> allocations;
    std::vector<uintptr_t> dataPages;
    std::unique_ptr<hx::DebugWatch> watch;
    std::shared_ptr<HeldWorker> held;
    std::string error;
    std::string cleanupFailure;
    bool cleaned = false;
    bool clean = false;

    ~NativeCase() { if (!cleaned) try { cleanup(); } catch (...) {} }
    std::shared_ptr<hx::Target> attach(std::shared_ptr<NativeBridge> bridge = {}) {
        if (bridge) bridges.push_back(bridge);
        auto target = bridge ? std::make_shared<hx::Target>(bridge->target_ops()) : std::make_shared<hx::Target>();
        targets.push_back({target});
        if (!target->attach(fixture->pid, error)) return {};
        targets.back().session = target->pin_session().identity();
        return target;
    }
    void capture(std::shared_ptr<DebugController> controller) {
        const auto status = controller->status();
        if (status.pid != fixture->pid || !status.recoveryID)
            throw std::runtime_error("controller identity does not belong to this held fixture");
        controllers.push_back({controller, status.recoveryID, {}});
        auto& owner = controllers.back();
        if (!await([&] { return !controller->status().workerAlive || controller->status().workerThreadID != 0; }))
            throw std::runtime_error("controller worker did not publish its native TID");
        const auto ready = controller->status();
        if (ready.workerAlive) {
            owner.worker.value = OpenThread(SYNCHRONIZE | THREAD_QUERY_INFORMATION, FALSE, ready.workerThreadID);
            if (!owner.worker.value || GetProcessIdOfThread(owner.worker.value) != GetCurrentProcessId() ||
                GetThreadId(owner.worker.value) != ready.workerThreadID)
                throw std::runtime_error("cannot pin this fixture's exact debugger worker thread");
        }
    }
    std::shared_ptr<DebugController> reserve(const std::shared_ptr<hx::Target>& target) {
        auto controller = target->reserve_debugger(error);
        if (controller) capture(controller);
        return controller;
    }
    void observe(const std::shared_ptr<hx::Target>& target) {
        const auto status = target->debugger_status();
        if (status.recoveryID && status.pid != fixture->pid)
            throw std::runtime_error("observed debugger identity does not belong to this fixture");
        if (status.recoveryID) controllers.push_back({{}, status.recoveryID, {}});
    }
    void forget(const std::shared_ptr<DebugController>& controller) {
        for (auto& owner : controllers) if (owner.id == controller->status().recoveryID) owner.controller.reset();
    }
    void forget(const std::shared_ptr<hx::Target>& target) {
        for (auto& owner : targets) if (owner.target == target) owner.target.reset();
    }
    void allocation(const std::shared_ptr<hx::Target>& target, uintptr_t address) {
        if (address) allocations.push_back({target, address});
    }
    uintptr_t data_page() {
        dataPages.push_back(0); // Bookkeeping exists before the remote allocation.
        dataPages.back() = reinterpret_cast<uintptr_t>(VirtualAllocEx(fixture->process.value, nullptr, 4096,
                                                                     MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        return dataPages.back();
    }
    bool drain_debuggers() {
        bool okay = true;
        if (watch) okay = watch->stop(&error) && okay;
        for (auto& owner : controllers) if (owner.controller)
            okay = owner.controller->stop(&error) && okay;
        for (auto& owner : targets) if (owner.target)
            okay = owner.target->retry_debugger_cleanup(&error) && okay;
        const auto orphans = hx::orphaned_debugger_recoveries();
        for (auto& owner : controllers) for (const auto& orphan : orphans)
            if (orphan.recoveryID == owner.id && orphan.pid == fixture->pid)
                okay = hx::retry_orphaned_debugger_recovery(owner.id, &error) && okay;
        return okay;
    }
    bool retire_target_orphans() {
        bool okay = true;
        const auto orphans = hx::orphaned_target_recoveries();
        for (const auto& owner : targets) for (const auto& orphan : orphans)
            if (orphan.recoveryID == owner.session && orphan.pid == fixture->pid)
                okay = hx::retry_orphaned_target_recovery(owner.session, &error) && okay;
        return okay;
    }
    bool cleanup() {
        if (cleaned) return clean;
        for (auto& bridge : bridges) bridge->clear();
        bool okay = await([&] { return drain_debuggers(); });
        if (!okay) {
            fixture->request_stop();
            if (WaitForSingleObject(fixture->process.value, kTimeout) != WAIT_OBJECT_0) fixture->terminate();
            okay = await([&] { return drain_debuggers(); });
        }
        if (held && (okay || WaitForSingleObject(held->thread.value, 0) == WAIT_OBJECT_0))
            okay = held->release() && okay;
        for (auto& page : dataPages) if (page) {
            if (WaitForSingleObject(fixture->process.value, 0) == WAIT_OBJECT_0 ||
                (okay && VirtualFreeEx(fixture->process.value, reinterpret_cast<void*>(page), 0, MEM_RELEASE))) page = 0;
            else okay = false;
        }
        for (auto& allocation : allocations) if (allocation.address) {
            if (allocation.target->free_exec(allocation.address)) allocation.address = 0;
            else okay = false;
        }
        if (!okay && fixture->alive()) {
            fixture->request_stop();
            if (WaitForSingleObject(fixture->process.value, kTimeout) != WAIT_OBJECT_0) fixture->terminate();
            drain_debuggers();
            if (held) held->release();
            for (auto& allocation : allocations) if (allocation.address && allocation.target->free_exec(allocation.address))
                allocation.address = 0;
        }
        for (auto& owner : targets) if (owner.target) {
            bool detached = await([&] { return owner.target->detach(&error); });
            if (!detached && cleanupFailure.empty()) cleanupFailure = "held Target detach: " + error;
            okay = detached && okay;
        }
        allocations.clear();
        for (auto& owner : controllers) {
            if (owner.worker.value) {
                bool exited = WaitForSingleObject(owner.worker.value, kTimeout) == WAIT_OBJECT_0;
                if (!exited && cleanupFailure.empty()) cleanupFailure = "owned debugger worker has not exited";
                okay = exited && okay;
            }
            okay = owner.worker.close() && okay;
            owner.controller.reset();
        }
        watch.reset();
        for (auto& owner : targets) owner.target.reset();
        okay = await([&] { return retire_target_orphans(); }) && okay;
        for (const auto& orphan : hx::orphaned_debugger_recoveries())
            if (orphan.pid == fixture->pid) okay = false;
        for (const auto& orphan : hx::orphaned_target_recoveries())
            if (orphan.pid == fixture->pid) okay = false;
        for (const auto& bridge : bridges) {
            bool balanced = bridge->balanced();
            if (!balanced && cleanupFailure.empty()) cleanupFailure = "native bridge after destruction: " + bridge->diagnostic();
            okay = balanced && okay;
        }
        cleaned = true;
        clean = okay && !fixture->terminated;
        return clean;
    }
};

bool released(const hx::DebugControllerStatus& status) noexcept {
    return status.phase == DebugPhase::Released && !status.attached && !status.eventOutstanding &&
        !status.workerAlive && !status.byteRecoveryPending && !status.ownedSuspensions &&
        !status.registerRestores && !status.ownedHandles;
}

bool exact_site(const hx::Target& target, const Fixture& fixture) {
    std::array<unsigned char, 6> bytes{};
    return target.read(fixture.shared->codeSite, bytes.data(), bytes.size()) && bytes == kSiteBytes;
}

bool full_views(const std::vector<DebugThreadView>& views) {
    if (views.empty()) return false;
    for (size_t i = 0; i < views.size(); ++i) {
        const auto& view = views[i];
        if (!view.tid || !view.context.Rip || !view.context.Rsp ||
            (view.context.ContextFlags & (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)) !=
                (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)) return false;
        for (size_t j = 0; j < i; ++j) if (views[j].tid == view.tid) return false;
    }
    return true;
}

hx::DebugStoppedWork safe_read_only_recovery() {
    return [](const std::vector<DebugThreadView>&, std::string&) { return DebugWorkResult::Complete; };
}

struct MarkerRecovery : std::enable_shared_from_this<MarkerRecovery> {
    std::shared_ptr<hx::Target> target;
    uintptr_t address = 0;
    std::atomic<size_t> calls{0};

    DebugWorkResult restore(std::string& error) {
        ++calls;
        LONG observed = 1;
        if (!target->retry_write_cleanup(&error)) {
            error = "owned NX marker cache/protection debt is not verified";
            return DebugWorkResult::RecoveryPending;
        }
        if (target->read(address, &observed, sizeof(observed)) && observed == 0 &&
            !target->write_cleanup_status().pending()) return DebugWorkResult::Complete;
        const LONG zero = 0;
        target->write(address, &zero, sizeof(zero));
        const bool drained = target->retry_write_cleanup(&error);
        observed = 1;
        if (!drained || !target->read(address, &observed, sizeof(observed)) || observed != 0 ||
            target->write_cleanup_status().pending()) {
            error = "owned NX marker/cache recovery is not verified; keep the original event held";
            return DebugWorkResult::RecoveryPending;
        }
        return DebugWorkResult::Complete;
    }
    hx::DebugStoppedWork callback() {
        // The durable closure owns its Target wrapper and address, never stack refs.
        return [owner = shared_from_this()]
            (const std::vector<DebugThreadView>&, std::string& error) {
                return owner->restore(error);
            };
    }
};

void stopped_marker(NativeCase& owner, Report& report, const std::string& label) {
    auto bridge = std::make_shared<NativeBridge>(owner.fixture->pid);
    auto target = owner.attach(bridge);
    report.require(!!target, label + " attaches to the already-running owned fixture: " + owner.error);
    struct Probe {
        bool barrier = false, contexts = false, stable = false, marker = false, restored = false;
        std::string markerError;
    };
    auto probe = std::make_shared<Probe>();
    auto recovery = std::make_shared<MarkerRecovery>();
    recovery->target = target;
    recovery->address = owner.data_page();
    report.require(recovery->address != 0, label + " owns a private committed NX data page before debugger acquisition");
    const DWORD caller = GetCurrentThreadId();
    const bool result = target->run_stopped(
        [target, bridge, probe, recovery, fixture = owner.fixture, caller]
        (const std::vector<DebugThreadView>& views, std::string& error) {
            const auto before = target->debugger_status();
            const auto native = bridge->snapshot();
            probe->barrier = before.phase == DebugPhase::Stopped && before.attached && before.eventOutstanding &&
                before.workerAlive && before.workerThreadID == GetCurrentThreadId() && before.workerThreadID != caller &&
                native.worker == before.workerThreadID && native.eventHeld && native.event.dwProcessId == fixture->pid &&
                before.ownedSuspensions == views.size();
            probe->contexts = full_views(views) && std::any_of(views.begin(), views.end(), [&](const auto& view) {
                return view.tid == fixture->primaryTID;
            });
            if (!probe->barrier || !probe->contexts) {
                error = "read-only callback did not receive a genuine complete stopped barrier";
                return DebugWorkResult::Refused;
            }
            const LONG64 calls = load(fixture->shared->totalCalls);
            const LONG64 created = load(fixture->shared->threadsCreated);
            Sleep(15); // The worker still owns this exact native event throughout.
            const auto after = target->debugger_status();
            const auto retained = bridge->snapshot();
            probe->stable = calls == load(fixture->shared->totalCalls) && created == load(fixture->shared->threadsCreated) &&
                after.phase == DebugPhase::Stopped && after.eventOutstanding && after.recoveryID == before.recoveryID &&
                retained.eventHeld && std::memcmp(&native.event, &retained.event, sizeof(DEBUG_EVENT)) == 0 &&
                native.successes[op_index(Op::Continue)] == retained.successes[op_index(Op::Continue)];
            MEMORY_BASIC_INFORMATION original{}, restored{};
            LONG initial = 1;
            const bool nx = VirtualQueryEx(fixture->process.value, reinterpret_cast<void*>(recovery->address),
                                          &original, sizeof(original)) == sizeof(original) && original.State == MEM_COMMIT &&
                (original.Protect & 0xff) == PAGE_READWRITE && target->read(recovery->address, &initial, sizeof(initial)) && !initial;
            if (!nx || !probe->stable) {
                error = "fixture NX marker or stop stability could not be verified";
                return DebugWorkResult::Refused;
            }
            const LONG marker = 0x13579;
            LONG observed = 0;
            probe->marker = target->write(recovery->address, &marker, sizeof(marker)) &&
                target->read(recovery->address, &observed, sizeof(observed)) && observed == marker &&
                !target->write_cleanup_status().pending();
            if (!probe->marker) probe->markerError = target->write_cleanup_status().error;
            const auto recoveryResult = recovery->restore(error);
            probe->restored = recoveryResult == DebugWorkResult::Complete &&
                VirtualQueryEx(fixture->process.value, reinterpret_cast<void*>(recovery->address), &restored, sizeof(restored)) == sizeof(restored) &&
                restored.Protect == original.Protect && !target->write_cleanup_status().pending() && exact_site(*target, *fixture);
            if (!probe->restored) return DebugWorkResult::RecoveryPending;
            return probe->marker ? DebugWorkResult::Complete : DebugWorkResult::Refused;
        }, recovery->callback(), owner.error);
    owner.observe(target);
    report.expect(probe->barrier, label + " publishes actual Stopped/event/native caller and one increment per view");
    report.expect(probe->contexts, label + " captures unique nonzero TIDs and full RIP/RSP contexts including primary");
    report.expect(probe->stable, label + " holds the same real event with calls/churn unchanged for 15ms");
    report.expect(probe->marker && probe->restored, label + " admits only the stopped worker's NX write/readback/restore with A2 drained: " + probe->markerError);
    report.require(result, label + " reports Complete only after native release: " + owner.error);
    report.require(released(target->debugger_status()) && !hx::debugger_process_reserved(owner.fixture->pid),
                   label + " has no pending debugger, attach, handle or suspension debt");
    report.require(exact_site(*target, *owner.fixture), label + " leaves original B8 01 00 00 00 C3 unchanged");
}

void shared_reservation(NativeCase& owner, Report& report, const std::string& label) {
    auto first = owner.attach();
    auto second = owner.attach();
    report.require(first && second, label + " opens two independent attachments to the same running child");
    const uintptr_t markerAddress = owner.data_page();
    report.require(markerAddress != 0, label + " prepares a genuinely writable private NX marker for exclusion");
    const uintptr_t allocation = second->alloc_exec(0, 64);
    owner.allocation(second, allocation);
    report.require(allocation != 0, label + " owns one blank unpublished allocation solely to test free exclusion");
    auto controller = owner.reserve(first);
    report.require(!!controller, label + " reserves Starting synchronously before dispatch: " + owner.error);
    report.require(controller->status().phase == DebugPhase::Starting && !controller->status().attached &&
                   hx::debugger_process_reserved(owner.fixture->pid), label + " Starting already owns the shared process ledger");
    auto rejected = second->reserve_debugger(owner.error);
    report.expect(!rejected, label + " rejects a second Target reservation");
    if (rejected) { owner.capture(rejected); rejected->stop(&owner.error); }
    owner.watch = std::make_unique<hx::DebugWatch>();
    const bool watched = owner.watch->start(*second, owner.fixture->address(offsetof(SharedState, totalCalls)), 8, true, owner.error);
    report.expect(!watched, label + " rejects other-attachment Find Writes before native attach");
    if (watched) owner.watch->stop(&owner.error);
    auto otherCalls = std::make_shared<std::atomic<size_t>>(0);
    const bool otherWork = second->run_stopped([otherCalls](const auto&, std::string&) {
        ++*otherCalls;
        return DebugWorkResult::Complete;
    }, safe_read_only_recovery(), owner.error);
    owner.observe(second);
    report.expect(!otherWork && !otherCalls->load(), label + " refuses other-attachment stopped work without invoking it");
    const LONG marker = 0x2468;
    const bool wrote = second->write(markerAddress, &marker, sizeof(marker));
    LONG observed = 1;
    report.expect(!wrote && second->read(markerAddress, &observed, sizeof(observed)) && !observed &&
                  !second->write_cleanup_status().pending(), label + " denies raw cross-attachment NX write with unchanged bytes");
    const uintptr_t blockedAllocation = second->alloc_exec(0, 64);
    owner.allocation(second, blockedAllocation);
    report.expect(blockedAllocation == 0, label + " denies other-attachment allocation while Starting");
    const bool freed = second->free_exec(allocation);
    if (freed) for (auto& item : owner.allocations) if (item.address == allocation) item.address = 0;
    MEMORY_BASIC_INFORMATION memory{};
    report.expect(!freed && VirtualQueryEx(owner.fixture->process.value, reinterpret_cast<void*>(allocation),
                  &memory, sizeof(memory)) == sizeof(memory) && memory.State == MEM_COMMIT,
                  label + " refuses freeing the exact other-owned live allocation");
    auto recovery = std::make_shared<MarkerRecovery>();
    recovery->target = second;
    recovery->address = markerAddress;
    // Usually read-only. If exclusion was broken, repair only this owned NX field
    // under the original reservation before reporting the failure and releasing.
    const bool completed = controller->run_stopped(recovery->callback(), recovery->callback(), owner.error);
    report.require(completed && released(controller->status()), label + " releases the first reservation safely: " + owner.error);
    auto next = owner.reserve(second);
    report.require(!!next, label + " admits the other attachment after complete release");
    const bool reused = next->run_stopped([](const auto& views, std::string&) {
        return full_views(views) ? DebugWorkResult::Complete : DebugWorkResult::Refused;
    }, safe_read_only_recovery(), owner.error);
    report.require(reused && released(next->status()), label + " runs real read-only work through the second attachment");
    report.require(exact_site(*first, *owner.fixture), label + " never mutates or executes code allocations/site");
}

void find_writes(NativeCase& owner, Report& report, const std::string& label) {
    owner.held = std::make_shared<HeldWorker>(stable_worker(*owner.fixture));
    bool prepared = owner.held->prepare(*owner.fixture);
    report.require(prepared, label + " identifies a persistent nonprimary worker and owns exactly one prior increment: " +
                   owner.held->problem + " (error=" + std::to_string(owner.held->errorCode) + ")");
    auto bridge = std::make_shared<NativeBridge>(owner.fixture->pid);
    bridge->heldOwner = owner.held;
    auto target = owner.attach(bridge);
    report.require(!!target, label + " attaches without changing the parent's held worker count");
    auto prior = std::make_shared<bool>(false);
    const DWORD parent = GetCurrentThreadId();
    const bool stopped = target->run_stopped([target, prior, parent](const auto& views, std::string&) {
        const auto status = target->debugger_status();
        *prior = status.phase == DebugPhase::Stopped && status.eventOutstanding && status.attached &&
            status.workerThreadID == GetCurrentThreadId() && status.workerThreadID != parent &&
            status.ownedSuspensions == views.size() && full_views(views);
        return *prior ? DebugWorkResult::Complete : DebugWorkResult::Refused;
    }, safe_read_only_recovery(), owner.error);
    owner.observe(target);
    report.require(stopped && *prior && owner.held->restored(), label + " preserves preexisting count/DRs through a native read-only stop");
    bridge->next_worker();
    owner.watch = std::make_unique<hx::DebugWatch>();
    const uintptr_t watchedAddress = owner.fixture->address(offsetof(SharedState, totalCalls));
    report.require((watchedAddress & 7) == 0, label + " watches the real remote aligned eight-byte totalCalls");
    const uint64_t session = target->pin_session().identity();
    for (int repeat = 0; repeat < 2; ++repeat) {
        const std::string pass = label + " watch " + std::to_string(repeat + 1);
        const bool started = owner.watch->start(*target, watchedAddress, 8, true, owner.error);
        owner.observe(target);
        report.require(started && await([&] { return target->debugger_status().phase == DebugPhase::Watching || owner.watch->pending() && !owner.watch->running(); }) &&
                        target->debugger_status().phase == DebugPhase::Watching, pass + " reaches native Watching: " + owner.error +
                        "; " + owner.watch->status() + "; " + target->debugger_status().error + "; " + bridge->diagnostic());
        report.require(target->debugger_status().ownedSuspensions == 0 &&
                       WaitForSingleObject(owner.fixture->primary.value, 0) == WAIT_TIMEOUT,
                       pass + " leaves main/churn runnable, with no controller-owned increment");
        report.require(await([&] {
            const auto hits = owner.watch->hits();
            return !owner.fixture->alive() || std::any_of(hits.begin(), hits.end(), [](const auto& hit) { return hit.count >= 2; }) ||
                target->debugger_status().phase == DebugPhase::RecoveryPending;
        }, 10000), pass + " receives repeated real writes before its deadline");
        const auto hits = owner.watch->hits();
        bool valid = !hits.empty();
        bool repeated = false;
        for (const auto& hit : hits) {
            valid = valid && hit.tid && hit.tid != owner.fixture->primaryTID && hit.tid != owner.held->tid && hit.rip &&
                hit.context.Rip == hit.rip && hit.context.Rsp && hit.count && hit.context.Dr0 == watchedAddress &&
                (hit.context.Dr6 & 1) && (hit.context.Dr7 & 1) &&
                (hit.context.ContextFlags & (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)) == (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS) &&
                hit.stackWords == hx::DebugHit::kStackWords;
            repeated = repeated || hit.count >= 2;
        }
        report.require(valid && repeated && owner.fixture->alive(), pass + " captures genuine RIP/TID/full-context/count evidence, never the held worker: " +
            bridge->diagnostic() + "; " + target->debugger_status().error + "; " + owner.fixture->diagnostic());
        const bool stoppedWatch = owner.watch->stop(&owner.error);
        report.require(stoppedWatch && !owner.watch->pending() && released(target->debugger_status()),
                        pass + " stops and releases every debugger obligation: " + owner.error +
                        " (error=" + std::to_string(target->debugger_status().errorCode) + "); " + bridge->diagnostic());
        report.require(bridge->snapshot().forwardedSteps == 0, pass + " handles every fixture-owned hardware exception: " + bridge->diagnostic());
        report.require(owner.held->restored(), pass + " restores exact DR0/DR6/DR7 and untouched parent-seeded DR1-3: " +
            bridge->diagnostic() + "; " + owner.held->diagnostic() + "; " + owner.fixture->diagnostic() +
            " liveTermDischarged=" + std::to_string(target->debugger_status().liveTerminalDischarged) +
            " disarmR=" + std::to_string(target->debugger_status().disarmByRestore) +
            "/V=" + std::to_string(target->debugger_status().disarmByVerified) +
            "/E=" + std::to_string(target->debugger_status().disarmByExit) +
            "/T=" + std::to_string(target->debugger_status().disarmByTerminalEvent) +
            "/P=" + std::to_string(target->debugger_status().disarmByProcessExit) +
            "/A=" + std::to_string(target->debugger_status().armedAtDetach));
        report.require(target->pin_session().identity() == session && exact_site(*target, *owner.fixture),
                       pass + " reuses the held Target session without code mutation");
        const bool progressing = owner.fixture->progress();
        report.require(progressing, pass + " resumes real calls and main-owned thread churn: " +
            bridge->diagnostic() + "; " + owner.fixture->diagnostic());
        bridge->next_worker();
    }
    report.require(owner.held->release(), label + " restores parent-introduced registers and ResumeThread returns exactly 1");
}

struct FaultCase { Op operation; const char* name; bool acquisition; bool file; };
constexpr FaultCase kFaults[] = {
    {Op::Kill, "KillOnExit", true, false},
    {Op::Continue, "Continue acquisition", true, false},
    {Op::Resume, "owned Resume", false, false},
    {Op::Detach, "Detach", false, false},
    {Op::Close, "owned thread Close", false, false},
    {Op::Close, "owned event-file Close", true, true},
};

void fault_case(NativeCase& owner, Report& report, const std::string& label, FaultCase fault, bool persistent) {
    auto bridge = std::make_shared<NativeBridge>(owner.fixture->pid);
    Handle stable;
    DWORD selectedTID = 0;
    if (fault.operation == Op::Resume || (fault.operation == Op::Close && !fault.file)) {
        Handle selected = stable_worker(*owner.fixture);
        stable.value = std::exchange(selected.value, nullptr);
        report.require(!!stable.value, label + " pins an actual stable worker object before attach");
        selectedTID = GetThreadId(stable.value);
    }
    auto target = owner.attach(bridge);
    report.require(!!target, label + " attaches with a per-instance native forwarding table");
    auto controller = owner.reserve(target);
    report.require(!!controller, label + " owns Starting and its exact native worker");
    const DWORD worker = controller->status().workerThreadID;
    if (fault.acquisition) bridge->arm(fault.operation, persistent, selectedTID, fault.file);
    auto calls = std::make_shared<std::atomic<size_t>>(0);
    const bool result = controller->run_stopped([bridge, calls, fault, persistent, selectedTID]
        (const auto& views, std::string&) {
            ++*calls;
            if (!full_views(views)) return DebugWorkResult::Refused;
            if (!fault.acquisition) bridge->arm(fault.operation, persistent, selectedTID, fault.file);
            return DebugWorkResult::Complete;
        }, safe_read_only_recovery(), owner.error);
    const auto pending = controller->status();
    const auto native = bridge->snapshot();
    report.require(!result && native.faultCalls && pending.phase == DebugPhase::RecoveryPending && pending.workerAlive &&
                   pending.pid == owner.fixture->pid && pending.workerThreadID == worker,
                   label + " reports real selected failure while retaining the original worker: " + owner.error);
    report.require(calls->load() == (fault.acquisition ? 0u : 1u) && !pending.byteRecoveryPending,
                   label + " never runs work after failed acquisition, and never replays completed work");
    report.require(owner.fixture->alive(), label + " keeps the actual child alive despite native failure");
    auto other = owner.attach();
    report.require(!!other && !other->reserve_debugger(owner.error) && hx::debugger_process_reserved(owner.fixture->pid),
                   label + " blocks a different attachment even for release-only debt");
    if (fault.operation == Op::Continue) {
        report.require(pending.eventOutstanding && native.eventHeld && native.continueFailed &&
                       native.failedEvent.dwProcessId == owner.fixture->pid && native.failedEvent.dwThreadId &&
                       native.failedContinueStatus == DBG_CONTINUE,
                       label + " retains the exact native event and disposition before any work");
    }
    if (fault.operation == Op::Resume) {
        report.require(!pending.attached && !pending.eventOutstanding && pending.ownedSuspensions == 1 &&
                       native.suspensions == 1 && native.successes[op_index(Op::Resume)] > 0 &&
                       native.successes[op_index(Op::Close)] > 0 && native.successes[op_index(Op::Detach)] == 1,
                       label + " tries independent resumes/closes/continue/detach while retaining only the failed increment");
    }
    if (fault.operation == Op::Detach) {
        report.require(pending.attached && !pending.eventOutstanding && !pending.ownedSuspensions &&
                       !pending.registerRestores && native.successes[op_index(Op::Resume)] > 0,
                       label + " retains only detach debt after independent count/event cleanup");
    }
    if (fault.operation == Op::Close) {
        const bool actual = fault.file ? native.failedClose && GetFileType(native.failedClose) == FILE_TYPE_DISK :
            native.failedClose && GetProcessIdOfThread(native.failedClose) == owner.fixture->pid && GetThreadId(native.failedClose) == selectedTID;
        report.require(actual && pending.ownedHandles > 0, label + " faults an exact owned native file/thread handle, not a system-managed event handle");
    }
    if (persistent && fault.operation != Op::Kill) {
        const bool retried = controller->stop(&owner.error);
        report.require(!retried && controller->status().pending() && controller->status().workerAlive &&
                       controller->status().workerThreadID == worker, label + " persistent debt survives explicit same-worker retry");
        if (fault.operation == Op::Continue) {
            const auto retained = bridge->snapshot();
            report.require(retained.eventHeld && retained.continueFailed && !retained.wrongEvent &&
                           std::memcmp(&retained.failedEvent, &native.failedEvent, sizeof(DEBUG_EVENT)) == 0,
                           label + " retries precisely the held event without replacing it");
        }
    }
    bridge->clear();
    const bool recovered = controller->retry(&owner.error);
    report.require(recovered && released(controller->status()), label + " clears the fault and releases natively: " + owner.error +
                   " (error=" + std::to_string(controller->status().errorCode) + ", break=" +
                   std::to_string(bridge->snapshot().breakError) + ")");
    const auto final = bridge->snapshot();
    report.require(final.worker == worker && bridge->balanced() && calls->load() == (fault.acquisition ? 0u : 1u),
                    label + " balances actual handles/counts on one worker without over-resume or work replay: " + bridge->diagnostic());
    if (fault.operation == Op::Continue) report.require(final.continuedExactFailure, label + " successfully continues the original failed native event");
    if (fault.operation == Op::Close) report.require(final.closedExactFailure, label + " successfully closes the exact retained owned handle");
    if (fault.operation == Op::Kill) report.require(final.successes[op_index(Op::Kill)] > 0 && owner.fixture->alive(),
                                                  label + " disables native default kill before the worker can leave");
    report.require(exact_site(*target, *owner.fixture), label + " leaves all fixture code unchanged");
    report.require(stable.close(), label + " explicitly closes the parent-held worker query handle");
}

void orphan_case(NativeCase& owner, Report& report, const std::string& label, Op operation) {
    auto bridge = std::make_shared<NativeBridge>(owner.fixture->pid);
    Handle stable = stable_worker(*owner.fixture);
    report.require(!!stable.value, label + " pins a stable fixture worker before attach");
    const DWORD tid = GetThreadId(stable.value);
    auto target = owner.attach(bridge);
    report.require(!!target, label + " owns a native Target attachment");
    const uint64_t session = target->pin_session().identity();
    auto controller = owner.reserve(target);
    report.require(!!controller, label + " reserves its durable native worker");
    const auto initial = controller->status();
    const bool completed = controller->run_stopped([bridge, operation, tid](const auto&, std::string&) {
        bridge->arm(operation, true, operation == Op::Close ? tid : 0);
        return DebugWorkResult::Complete;
    }, safe_read_only_recovery(), owner.error);
    report.require(!completed && controller->status().pending(), label + " retains persistent release-only failure");
    owner.forget(controller);
    controller.reset();
    owner.forget(target);
    target.reset();
    report.require(await([&] {
        for (const auto& orphan : hx::orphaned_debugger_recoveries())
            if (orphan.recoveryID == initial.recoveryID && orphan.pid == owner.fixture->pid)
                return orphan.orphaned && orphan.workerAlive && orphan.workerThreadID == initial.workerThreadID;
        return false;
    }), label + " enumerates the captured orphan ID with the original live worker after wrapper loss");
    auto other = owner.attach();
    report.require(!!other && !other->reserve_debugger(owner.error), label + " orphan debt still excludes another attachment");
    const bool failedRetry = hx::retry_orphaned_debugger_recovery(initial.recoveryID, &owner.error);
    report.require(!failedRetry && owner.fixture->alive(), label + " targeted retry cannot erase the persistent native debt");
    bridge->clear();
    const bool recovered = hx::retry_orphaned_debugger_recovery(initial.recoveryID, &owner.error);
    report.require(recovered && bridge->balanced(), label + " targeted clear/retry releases actual debugger resources: " + owner.error);
    report.require(await([&] {
        for (const auto& orphan : hx::orphaned_target_recoveries())
            if (orphan.recoveryID == session && orphan.pid == owner.fixture->pid) return true;
        return false;
    }), label + " separately retains the last Target process handle under its captured session ID");
    report.require(hx::retry_orphaned_target_recovery(session, &owner.error), label + " retires only that exact Target orphan");
    bool absent = true;
    for (const auto& orphan : hx::orphaned_debugger_recoveries()) if (orphan.recoveryID == initial.recoveryID) absent = false;
    for (const auto& orphan : hx::orphaned_target_recoveries()) if (orphan.recoveryID == session) absent = false;
    report.require(absent && bridge->snapshot().worker == initial.workerThreadID, label + " has no captured orphan IDs left and never changed workers");
    auto next = owner.reserve(other);
    report.require(!!next && next->run_stopped([](const auto& views, std::string&) {
        return full_views(views) ? DebugWorkResult::Complete : DebugWorkResult::Refused;
    }, safe_read_only_recovery(), owner.error), label + " admits fresh native read-only work after orphan recovery: " + owner.error +
        " status=" + std::to_string(static_cast<int>(other->debugger_status().phase)) +
        " attached=" + std::to_string(other->debugger_status().attached) +
        " pending=" + std::to_string(other->debugger_status().pending()));
    report.require(exact_site(*other, *owner.fixture) && stable.close(), label + " preserves code and explicitly closes its held thread handle");
}

bool active_watch_exit(Report& report, const std::shared_ptr<Fixture>& fixture, const std::string& label) {
    NativeCase owner(fixture);
    bool completed = false;
    try {
        auto bridge = std::make_shared<NativeBridge>(fixture->pid);
        auto target = owner.attach(bridge);
        owner.watch = std::make_unique<hx::DebugWatch>();
        report.require(target && owner.watch->start(*target, fixture->address(offsetof(SharedState, totalCalls)), 8, true, owner.error),
                       label + " starts an actual watch on the still-running fixture: " + owner.error);
        owner.observe(target);
        report.require(await([&] { return target->debugger_status().phase == DebugPhase::Watching && !owner.watch->hits().empty(); }),
                       label + " observes real Watching/hits before asking the child to exit");
        report.require(exact_site(*target, *fixture), label + " confirms the original code before terminal shutdown");
        fixture->request_stop();
        const bool terminalReleased = await([&] {
            return WaitForSingleObject(fixture->process.value, 0) == WAIT_OBJECT_0 && released(target->debugger_status());
        });
        report.require(terminalReleased, label + " continues native EXIT before held process exit and complete debugger release: " +
                       target->debugger_status().error + " restores=" + std::to_string(target->debugger_status().registerRestores) +
                       " suspensions=" + std::to_string(target->debugger_status().ownedSuspensions) + "; " +
                       bridge->diagnostic() + "; " + fixture->diagnostic());
        DWORD exitCode = 1;
        report.require(GetExitCodeProcess(fixture->process.value, &exitCode) && exitCode == 0 &&
                       target->debugger_status().processExited && !owner.watch->pending() && bridge->balanced(),
                       label + " confirms actual exit zero, original worker affinity and no remote/local debugger debt");
        completed = true;
    } catch (const TestFailure&) {
    } catch (const std::exception& error) {
        report.expect(false, label + " exception: " + error.what());
    }
    bool clean = owner.cleanup();
    report.expect(clean, label + " retires only captured Target/controller/worker owners after verified exit");
    return completed && clean;
}

// A3 publication proof on the owned native fixture: the admitted grammar is an
// unprefixed B8 imm32; ret leaf (hx_fixture_site) replaced by an E9 detour to a
// cave that is exactly B8 imm32; E9 continuation. Apply runs under the stopped
// debugger barrier, reads the installed entry and cave back, proves concurrent
// execution, refuses a second publisher without changing bytes, and restores the
// exact original leaf on Disable. The cave returns the same value as the original
// so the fixture's original==total invariant stays meaningful.
void admitted_publication(Report& report, const std::wstring& executable, const std::string& label) {
    auto fixture = std::make_shared<Fixture>();
    std::string error;
    const bool started = fixture->start(executable, error);
    report.require(started, label + " starts the owned fixture: " + error);
    if (!started) return;
    NativeCase owner(fixture);
    bool completed = false;
    try {
        report.require(fixture->alive(), label + " begins with the held external child alive");
        auto target = owner.attach();
        report.require(!!target, label + " attaches with the real native debugger operation table: " + owner.error);
        const uintptr_t site = fixture->shared->codeSite;
        std::array<unsigned char, 6> original{};
        report.require(target->read(site, original.data(), original.size()) && original == kSiteBytes,
                       label + " reads the admitted six-byte B8 01 00 00 00 C3 MASM leaf");
        char source[512]{};
        std::snprintf(source, sizeof(source),
            "[ENABLE]\nalloc(newmem,16,0x%llX)\nnewmem:\ndb B8 01 00 00 00\njmp returnhere\n"
            "0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n",
            static_cast<unsigned long long>(site), static_cast<unsigned long long>(site));
        hx::ActiveScript active;
        hx::AsmResult result;
        const bool enabled = hx::asm_enable(*target, source, label, active, result);
        report.require(enabled, label + " stopped admit/apply/readback publishes the leaf cave: " + result.error +
                       (result.line ? " (line " + std::to_string(result.line) + ")" : ""));
        std::array<unsigned char, 6> installed{};
        std::array<unsigned char, 10> cave{};
        const bool entryRead = target->read(site, installed.data(), installed.size()) && installed[0] == 0xE9;
        const bool caveRead = active.allocs.size() == 1 &&
            target->read(active.allocs[0].addr, cave.data(), cave.size()) &&
            cave[0] == 0xB8 && cave[1] == 1 && cave[2] == 0 && cave[3] == 0 && cave[4] == 0 && cave[5] == 0xE9;
        report.require(entryRead && caveRead && active.restore.size() == 1 && active.allocs.size() == 1,
                       label + " reads back the installed E9 entry and B8 01 00 00 00 E9 continuation cave");
        const LONG64 calls = load(fixture->shared->totalCalls);
        const bool executed = await([&] {
            return load(fixture->shared->badResults) != 0 ||
                   (load(fixture->shared->totalCalls) >= calls + 1000 && load(fixture->shared->modifiedCalls) == 0);
        }, 2000);
        report.require(executed && load(fixture->shared->badResults) == 0 && load(fixture->shared->modifiedCalls) == 0,
                       label + " executes the installed leaf concurrently with original==total and zero bad results: " +
                       fixture->diagnostic());
        std::array<unsigned char, 6> retained{};
        hx::ActiveScript refused;
        hx::AsmResult refusal;
        std::vector<hx::ActiveScript> busy{active};
        const bool second = hx::asm_enable(*target, source, "overlap", refused, refusal, false, &busy);
        busy.clear(); // A copied ActiveScript pins the exact session until destroyed.
        report.require(!second && !refusal.error.empty() && target->read(site, retained.data(), retained.size()) &&
                       retained == installed && !target->write_cleanup_status().pending(),
                       label + " refuses a second overlapping publication without changing entry bytes: " + refusal.error);
        const bool disabled = hx::asm_disable(*target, active, &error);
        std::array<unsigned char, 6> restored{};
        report.require(disabled && active.restore.empty() && active.allocs.empty() &&
                       target->read(site, restored.data(), restored.size()) && restored == original,
                       label + " restores the exact original leaf bytes and clears its undo: " + error);
        auto owners = target->exec_allocations();
        report.require(owners.size() == 1 && owners[0].life == hx::ExecAllocationLife::Retired,
                       label + " retains the published cave as Retired ownership, never freed while the process lives");
        report.require(released(target->debugger_status()) && !hx::debugger_process_reserved(fixture->pid),
                       label + " leaves no debugger attach/event/handle/suspension debt after Disable");
        fixture->request_stop();
        report.require(WaitForSingleObject(fixture->process.value, kTimeout) == WAIT_OBJECT_0,
                       label + " confirms the exact child exits after the publication cycle: " + fixture->diagnostic());
        report.require(fixture->finish(), label + " confirms actual exit 0 with original==total and no bad/modified/marker result: " +
                       fixture->diagnostic());
        const bool detached = target->detach(&error);
        report.require(detached, label + " detaches only after exact exit retires the retained cave: " + error +
                       "; debugger=" + target->debugger_status().error +
                       "; cleanup=" + std::to_string(target->write_cleanup_status().pending()) +
                       "; exec=" + std::to_string(target->exec_allocations().size()) +
                       "; life=" + std::to_string(static_cast<int>(target->liveness())));
        report.require(target->exec_allocations().empty(), label + " exact held exit discharges retained executable ownership");
        completed = true;
    } catch (const TestFailure&) {
    } catch (const std::exception& failure) {
        report.expect(false, label + " exception: " + failure.what());
    }
    bool clean = owner.cleanup();
    report.expect(clean, label + " retires only its own Target/controller/worker owners: " + owner.cleanupFailure);
    report.expect(fixture->close(), label + " closes its own primary/process/view/mapping handles");
    (void)completed;
}

template<class Body>
bool run_case(Report& report, const std::shared_ptr<Fixture>& fixture, const std::string& label, Body&& body) {
    NativeCase owner(fixture);
    try {
        report.require(fixture->alive(), label + " begins with the held external child alive");
        body(owner, report, label);
    } catch (const TestFailure&) {
    } catch (const std::exception& error) {
        report.expect(false, label + " exception: " + error.what());
    } catch (...) {
        report.expect(false, label + " unexpected exception");
    }
    bool clean = false;
    try {
        clean = owner.cleanup();
        report.expect(clean, label + " explicitly closes/retires only its own captured resources and IDs: " + owner.cleanupFailure);
    } catch (const std::exception& error) {
        report.expect(false, label + " cleanup exception: " + error.what());
    }
    const bool progressing = fixture->progress();
    report.expect(progressing, label + " returns to genuine original-call progress and serial churn: " + fixture->diagnostic());
    return clean && progressing;
}

} // namespace

void test_debugger_native(const std::function<void(bool, const std::string&)>& check) {
    Report report{check};
    std::array<wchar_t, 32768> path{};
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!report.expect(length && length < path.size(), "locates the actual current harness executable")) return;
    std::wstring executable(path.data(), length);
    const size_t separator = executable.find_last_of(L"\\/");
    if (!report.expect(separator != std::wstring::npos, "resolves the harness directory safely")) return;
    executable.resize(separator + 1);
    executable += L"hexforge_patch_fixture.exe";
    const DWORD attributes = GetFileAttributesW(executable.c_str());
    if (!report.expect(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY),
                       "requires the external hexforge_patch_fixture.exe; missing setup is FAIL, never skip")) return;
    DWORD baseline = 0;
    bool warmed = false;
    for (int cycle = 0; cycle < 3; ++cycle) {
        const std::string label = cycle == 0 ? "warm-up" : "measured cycle " + std::to_string(cycle);
        DWORD before = 0;
        report.require(GetProcessHandleCount(GetCurrentProcess(), &before) != FALSE, label + " captures the exact parent handle baseline");
        bool continuing = true;
        {
            auto fixture = std::make_shared<Fixture>();
            std::string error;
            const bool started = fixture->start(executable, error);
            if (report.expect(started && fixture->pid != GetCurrentProcessId() && fixture->primaryTID &&
                              load(fixture->shared->threadsCreated) >= 7, label + " proves normal running ready/calls/churn BEFORE Target/debug attach (pid=" +
                              std::to_string(fixture->pid) + "): " + error)) {
                continuing = run_case(report, fixture, label + " stopped/NX", stopped_marker);
                if (continuing) continuing = run_case(report, fixture, label + " shared reservation", shared_reservation);
                if (continuing) continuing = run_case(report, fixture, label + " Find Writes/prior count", find_writes);
                for (const auto& fault : kFaults) for (bool persistent : {false, true}) {
                    if (!continuing) break;
                    const std::string test = label + " " + fault.name + (persistent ? " persistent" : " once");
                    continuing = run_case(report, fixture, test, [fault, persistent](auto& owner, auto& output, const auto& name) {
                        fault_case(owner, output, name, fault, persistent);
                    });
                }
                for (Op operation : {Op::Detach, Op::Close}) {
                    if (!continuing) break;
                    const std::string test = label + (operation == Op::Detach ? " detach orphan" : " owned-close orphan");
                    continuing = run_case(report, fixture, test, [operation](auto& owner, auto& output, const auto& name) {
                        orphan_case(owner, output, name, operation);
                    });
                }
                if (continuing) continuing = active_watch_exit(report, fixture, label + " active-watch exit");
            }
            if (fixture->process.value) {
                const bool finished = fixture->finish();
                report.expect(finished, label + " verifies actual child exit 0, original==total, bad/error/modified/marker/inCallee all zero: " + fixture->diagnostic());
            }
            report.expect(fixture->close(), label + " explicitly closes primary/process/view/mapping handles");
        }
        DWORD after = 0;
        report.require(GetProcessHandleCount(GetCurrentProcess(), &after) != FALSE, label + " measures parent handles after all child resources close");
        if (!cycle) { baseline = after; warmed = true; }
        else report.expect(warmed && before == baseline && after == baseline,
            label + " exact warmed handle balance before=" + std::to_string(before) + " after=" + std::to_string(after) +
            " baseline=" + std::to_string(baseline));
        if (!continuing) {
            report.expect(false, label + " aborts remaining native cases after unresolved OWNED cleanup; no success/skip is manufactured");
            return;
        }
    }
    admitted_publication(report, executable, "admitted native publication");
    report.expect(!report.failures, "ownership-only native regressions plus one admitted leaf publication complete (" +
                  std::to_string(report.assertions) + " checks); general code mutation/admission is NOT certified");
}

#ifdef HX_NATIVE_DEBUGGER_TEST_MAIN
#include <cstdio>
int main() {
    size_t checks = 0, failed = 0;
    try {
        test_debugger_native([&](bool okay, const std::string& text) {
            ++checks;
            if (!okay) { ++failed; std::printf("[FAIL] %s\n", text.c_str()); }
        });
    } catch (...) {
        ++failed;
        std::printf("[FAIL] native debugger runner did not complete\n");
    }
    std::printf("%zu native debugger checks, %zu failed\n", checks, failed);
    return failed ? 1 : 0;
}
#endif
