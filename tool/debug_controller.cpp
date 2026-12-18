#include "debug_controller.hpp"

#include <tlhelp32.h>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <utility>

namespace hx {
namespace {

constexpr size_t kMaxHits = 256;
constexpr DWORD kPollMilliseconds = 20;
constexpr auto kAcquireTimeout = std::chrono::seconds(5);
// Bounded proof-of-death wait for a thread that rejects SuspendThread with
// ERROR_ACCESS_DENIED while terminating: its handle signals shortly after. This
// is a wait on the exit object, not a retry/Sleep heuristic.
constexpr auto kTerminatingWait = std::chrono::milliseconds(50);
// Pre-detach quiesce: after disarm no new owned #DB can be generated, so the
// queued set is finite. Require one full drain cycle that observes ZERO owned
// #DBs before detaching. Exceeding the cap means the guarantee is broken (a
// disarm lie or a foreign slot), so fail closed instead of looping.
constexpr size_t kMaxQuiesceCycles = 10;
constexpr uint64_t kActivityTag = uint64_t(1) << 63;

bool valid_handle(HANDLE handle) noexcept {
    return handle && handle != INVALID_HANDLE_VALUE;
}



void assign_error(std::string* destination, const std::string& source) noexcept {
    if (!destination) return;
    try { *destination = source; }
    catch (...) { destination->clear(); }
}

void assign_error(std::string* destination, const char* source) noexcept {
    if (!destination) return;
    try { *destination = source; }
    catch (...) { destination->clear(); }
}

// snapshot_threads cannot return a failed-close handle. Native tables therefore
// keep one preallocated close obligation, which the worker also drains on release.
struct NativeDebugState {
    std::mutex mutex;
    HANDLE snapshot = nullptr;
};

BOOL native_attach(void*, DWORD pid) noexcept { return DebugActiveProcess(pid); }
BOOL native_detach(void*, DWORD pid) noexcept { return DebugActiveProcessStop(pid); }
BOOL native_kill_on_exit(void*, BOOL value) noexcept { return DebugSetProcessKillOnExit(value); }
BOOL native_break(void*, HANDLE process) noexcept { return DebugBreakProcess(process); }
BOOL native_wait(void*, DEBUG_EVENT* event, DWORD timeout) noexcept {
    return WaitForDebugEvent(event, timeout);
}
BOOL native_continue(void*, DWORD pid, DWORD tid, DWORD status) noexcept {
    return ContinueDebugEvent(pid, tid, status);
}

bool native_snapshot(void* context, DWORD pid, std::vector<DWORD>& tids) {
    auto& state = *static_cast<NativeDebugState*>(context);
    std::lock_guard lock(state.mutex);
    tids.clear();
    if (state.snapshot) {
        if (!CloseHandle(state.snapshot)) return false;
        state.snapshot = nullptr;
    }
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (!valid_handle(snapshot)) return false;
    state.snapshot = snapshot; // Adoption precedes enumeration and allocation.
    DWORD error = ERROR_SUCCESS;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    SetLastError(ERROR_SUCCESS);
    BOOL more = Thread32First(snapshot, &entry);
    if (!more && GetLastError() != ERROR_NO_MORE_FILES)
        error = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    try {
        while (more && error == ERROR_SUCCESS) {
            if (entry.dwSize < offsetof(THREADENTRY32, th32OwnerProcessID) + sizeof(entry.th32OwnerProcessID)) {
                error = ERROR_BAD_LENGTH;
                break;
            }
            if (entry.th32OwnerProcessID == pid) tids.push_back(entry.th32ThreadID);
            entry.dwSize = sizeof(entry);
            SetLastError(ERROR_SUCCESS);
            more = Thread32Next(snapshot, &entry);
            if (!more && GetLastError() != ERROR_NO_MORE_FILES)
                error = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
        }
    } catch (...) {
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (CloseHandle(snapshot)) state.snapshot = nullptr;
    else if (error == ERROR_SUCCESS) error = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    if (error != ERROR_SUCCESS) {
        tids.clear();
        SetLastError(error);
        return false;
    }
    return true;
}

HANDLE native_open_thread(void*, DWORD tid) noexcept {
    return OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME |
                      THREAD_QUERY_INFORMATION | SYNCHRONIZE, FALSE, tid);
}
DWORD native_thread_pid(void*, HANDLE thread) noexcept { return GetProcessIdOfThread(thread); }
DWORD native_thread_id(void*, HANDLE thread) noexcept { return GetThreadId(thread); }
DWORD native_wait_thread(void*, HANDLE thread) noexcept { return WaitForSingleObject(thread, 0); }
BOOL native_thread_exit_code(void*, HANDLE thread, DWORD* code) noexcept { return GetExitCodeThread(thread, code); }
DWORD native_suspend(void*, HANDLE thread) noexcept { return SuspendThread(thread); }
DWORD native_resume(void*, HANDLE thread) noexcept { return ResumeThread(thread); }
BOOL native_get_context(void*, HANDLE thread, CONTEXT* context) noexcept {
    return GetThreadContext(thread, context);
}
BOOL native_set_context(void*, HANDLE thread, const CONTEXT* context) noexcept {
    return SetThreadContext(thread, context);
}
bool native_read_process(void*, HANDLE process, uintptr_t address, void* out, size_t size) noexcept {
    SIZE_T read = 0;
    return ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), out, size, &read) &&
           read == size;
}
BOOL native_close(void*, HANDLE handle) noexcept { return CloseHandle(handle); }
DWORD native_last_error(void*) noexcept { return GetLastError(); }

// Read every live thread's debug registers before any attach. Each thread is
// suspended for the read and resumed immediately, so the caller's own suspend
// count (if any) is preserved. Any failure aborts with no partial baseline.
bool native_baseline_registers(void*, DWORD pid, std::vector<DebugRegisterBaseline>& out, std::string& error) {
    out.clear();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (!valid_handle(snapshot)) { error = "thread snapshot failed"; return false; }
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    DWORD code = ERROR_SUCCESS;
    SetLastError(ERROR_SUCCESS);
    BOOL more = Thread32First(snapshot, &entry);
    if (!more && GetLastError() != ERROR_NO_MORE_FILES) code = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    while (more && code == ERROR_SUCCESS) {
        if (entry.dwSize >= offsetof(THREADENTRY32, th32OwnerProcessID) + sizeof(entry.th32OwnerProcessID) &&
            entry.th32OwnerProcessID == pid) {
            HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_LIMITED_INFORMATION,
                                       FALSE, entry.th32ThreadID);
            if (!valid_handle(thread)) {
                // A thread that exited between snapshot and open is not a baseline
                // target; only a real open failure refuses the whole capture.
                DWORD openError = GetLastError();
                if (openError != ERROR_INVALID_PARAMETER && openError != ERROR_NOT_FOUND) {
                    code = openError ? openError : ERROR_GEN_FAILURE;
                    break;
                }
            } else {
                DWORD prior = SuspendThread(thread);
                if (prior == DWORD(-1)) {
                    DWORD suspendError = GetLastError();
                    DWORD exitCode = STILL_ACTIVE;
                    bool gone = GetExitCodeThread(thread, &exitCode) && exitCode != STILL_ACTIVE;
                    CloseHandle(thread);
                    if (!gone) { code = suspendError ? suspendError : ERROR_GEN_FAILURE; break; }
                } else {
                    CONTEXT context{};
                    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    SetLastError(ERROR_SUCCESS);
                    BOOL got = GetThreadContext(thread, &context);
                    DWORD getError = got ? ERROR_SUCCESS : (GetLastError() ? GetLastError() : ERROR_GEN_FAILURE);
                    DWORD resumed = ResumeThread(thread);
                    DWORD resumeError = resumed == DWORD(-1) ? (GetLastError() ? GetLastError() : ERROR_GEN_FAILURE) : ERROR_SUCCESS;
                    DWORD exitCode = STILL_ACTIVE;
                    bool gone = GetExitCodeThread(thread, &exitCode) && exitCode != STILL_ACTIVE;
                    CloseHandle(thread);
                    if (!got) {
                        if (!gone) { code = getError; break; }
                    } else if (resumeError != ERROR_SUCCESS) {
                        // A failed resume while the thread is still alive would leak
                        // an owned suspend; refuse rather than silently retain it.
                        code = resumeError;
                        break;
                    } else {
                        out.push_back(DebugRegisterBaseline{entry.th32ThreadID, context});
                    }
                }
            }
        }
        entry.dwSize = sizeof(entry);
        SetLastError(ERROR_SUCCESS);
        more = Thread32Next(snapshot, &entry);
        if (!more && GetLastError() != ERROR_NO_MORE_FILES) code = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    }
    CloseHandle(snapshot);
    if (code != ERROR_SUCCESS) { out.clear(); error = "debug-register baseline capture failed"; SetLastError(code); return false; }
    return true; // A partial list is expected under thread churn; uncovered threads use post-attach capture.
}

size_t native_owned_handles(void* context) noexcept {
    auto& state = *static_cast<NativeDebugState*>(context);
    std::lock_guard lock(state.mutex);
    return state.snapshot ? 1 : 0;
}

BOOL native_release_owned_handles(void* context) noexcept {
    auto& state = *static_cast<NativeDebugState*>(context);
    std::lock_guard lock(state.mutex);
    if (!state.snapshot) return TRUE;
    if (!CloseHandle(state.snapshot)) {
        return FALSE;
    }
    state.snapshot = nullptr;
    return TRUE;
}

bool complete_ops(const DebugOps& ops) noexcept {
    return ops.attach && ops.detach && ops.kill_on_exit && ops.break_process &&
           ops.wait_event && ops.continue_event && ops.snapshot_threads && ops.open_thread &&
           ops.thread_pid && ops.thread_id && ops.wait_thread && ops.suspend_thread &&
           ops.resume_thread && ops.get_context && ops.set_context && ops.close_handle && ops.last_error &&
           (bool(ops.owned_handles) == bool(ops.release_owned_handles));
}

// DR7 bits the debugger actually owns/observes: L0-G3 (0xFF), LE/GE (0x300),
// GD (0x2000) and each slot's R/W+LEN (0xFFFF0000). Reserved bits (notably the
// hardware-set read-only bit 10) are excluded so a freshly created thread does
// not read as an unowned register change.
constexpr DWORD64 kDr7Defined = 0xFFFF23FFull;
DWORD64 dr7_key(DWORD64 value) noexcept { return value & kDr7Defined; }

uintptr_t instruction_pointer(const CONTEXT& context) noexcept {
#if defined(_M_X64) || defined(__x86_64__)
    return static_cast<uintptr_t>(context.Rip);
#else
    return static_cast<uintptr_t>(context.Eip);
#endif
}

uintptr_t stack_pointer(const CONTEXT& context) noexcept {
#if defined(_M_X64) || defined(__x86_64__)
    return static_cast<uintptr_t>(context.Rsp);
#else
    return static_cast<uintptr_t>(context.Esp);
#endif
}

} // namespace

DebugOps DebugOps::win32() {
    DebugOps ops;
    ops.native = true;
    ops.kernel = true;
    ops.context = std::make_shared<NativeDebugState>();
    ops.attach = native_attach;
    ops.detach = native_detach;
    ops.kill_on_exit = native_kill_on_exit;
    ops.break_process = native_break;
    ops.wait_event = native_wait;
    ops.continue_event = native_continue;
    ops.snapshot_threads = native_snapshot;
    ops.open_thread = native_open_thread;
    ops.thread_pid = native_thread_pid;
    ops.thread_id = native_thread_id;
    ops.wait_thread = native_wait_thread;
    ops.thread_exit_code = native_thread_exit_code;
    ops.suspend_thread = native_suspend;
    ops.resume_thread = native_resume;
    ops.get_context = native_get_context;
    ops.set_context = native_set_context;
    ops.read_process = native_read_process;
    ops.close_handle = native_close;
    ops.last_error = native_last_error;
    ops.owned_handles = native_owned_handles;
    ops.release_owned_handles = native_release_owned_handles;
    ops.baseline_registers = native_baseline_registers;
    return ops;
}

struct DebugController::Impl {
    enum class Command { None, Watch, Work, Stop, Retry };
    enum class Life { Running, Exited, Unknown };

    struct Thread {
        DWORD tid = 0;
        HANDLE handle = nullptr;
        CONTEXT original{};          // exact state restored on release (baseline if known)
        CONTEXT baseline{};          // pre-attach debug registers, before Windows normalization
        CONTEXT captured{};
        CONTEXT pendingStepContext{};
        CONTEXT watchClearContext{};
        uint64_t closeAttempt = 0;
        bool baselineValid = false;
        bool originalValid = false;
        bool suspensionOwned = false;
        bool restorePending = false;
        bool armed = false;
        bool exited = false;
        bool terminalContinued = false;
        bool pendingWatchStep = false;
        bool createEventObserved = false;
        bool armAttempted = false;
        // Authoritative per-thread ownership of DR0. It stays true from the
        // moment arming may have taken effect until this exact thread is either
        // proven disarmed (restored) or proven dead by its handle signalling.
        // It deliberately outlives watchDrainPending and any drain heuristic.
        bool ownsDr0 = false;
        // Set ONLY by an authoritative GetThreadContext read-back under a drain
        // barrier that shows the exact original registers; cleared by arm(). A
        // detach is refused unless this is true or the thread is proven dead.
        bool verifiedDisarmed = false;
        bool watchClearPending = false;
        bool captureExitPending = false;
    };

    struct File {
        HANDLE handle = nullptr;
        uint64_t closeAttempt = 0;
    };

    // DR0 ownership that survives deletion of a Thread record. Thread records can
    // be retired or reincarnated under a reused numeric TID; this registry is the
    // authority that "some live thread may still raise our DR0", so a detach can
    // never happen while it is non-empty and a late #DB is still claimable.
    struct ArmedTid {
        DWORD tid = 0;
        uintptr_t address = 0;
    };

    struct Activity {
        ProcessActivityBinding binding;
        const void* realm = nullptr;
        DWORD pid = 0;
        std::mutex mutex;
        std::mutex operationMutex;
        std::condition_variable cv;
        ProcessActivityStatus published;
        std::shared_ptr<Activity> registryNext;
        std::string callbackError;
        bool starting = true;
        bool finalizing = false;
        bool registered = false;
        bool reservationExited = false; // Registry::mutex only.
        DWORD finalizingThread = 0;
        DWORD operationThread = 0;

        Activity(const ProcessActivityBinding& value, DWORD processID, const void* processRealm)
            : binding(value), realm(processRealm), pid(processID) {
            published.pid = pid;
            published.phase = DebugPhase::Starting;
            published.error.reserve(512);
            callbackError.reserve(512);
        }

        ProcessActivityStatus status() {
            std::lock_guard lock(mutex);
            return published;
        }

        Life query_life();
        bool retry(bool complete, std::string* error);
        void unregister();
    };

    struct Registry {
        std::mutex mutex;
        std::shared_ptr<Impl> head;
        std::shared_ptr<Activity> activities;
        uint64_t generation = 0;
        uint64_t lastID = 0;
        uint64_t lastActivityID = 0;
    };

    static Registry& registry() {
        // Recovery workers can outlive every UI/static owner. This mutex and list
        // must not be torn down by static destruction while a worker owns debt.
        static Registry* value = new Registry;
        return *value;
    }

    DebugProcessBinding binding;
    const DebugOps& ops;
    std::mutex mutex;
    std::condition_variable cv;
    std::mutex submitMutex;
    DebugControllerStatus published;
    std::vector<DebugHit> hitList;
    std::vector<Thread> threads;
    std::vector<File> files;
    std::vector<size_t> capturedIndices;
    std::vector<DebugThreadView> views;
    std::vector<ArmedTid> armedTids;
    std::vector<DWORD> firstSnapshot;
    std::vector<DWORD> secondSnapshot;
    std::vector<size_t> bootstrapThreads;
    std::vector<DebugRegisterBaseline> preAttachBaseline;
    std::shared_ptr<Impl> registryNext;
    std::thread::id workerID;
    Command command = Command::None;
    DebugWatchSpec commandWatch{};
    DebugStoppedWork commandWork;
    DebugStoppedWork commandRecovery;
    DebugStoppedWork recovery;
    uint64_t commandSequence = 0;
    uint64_t acknowledgedSequence = 0;
    bool commandResult = false;
    bool activated = false;
    bool cancelled = false;
    bool workerStarted = false;
    bool orphanStopRequested = false;
    bool registered = false;
    bool finalizing = false; // Protected by mutex; native release is already complete.
    bool reservationExited = false; // Accessed only under Registry::mutex.
    DebugPhase phase = DebugPhase::Starting;
    bool attached = false;
    bool killPending = false;
    bool eventOutstanding = false;
    bool eventPrepared = false;
    bool eventModuleNotified = false;
    bool bootstrapPending = false;
    bool breakPending = false;
    bool processExited = false;
    bool processExitObserved = false;
    bool exitConfirmationPending = false;
    bool byteRecoveryPending = false;
    bool releasing = false;
    bool opaqueCloseAttempted = false;
    bool watchDrainPending = false;
    // True once any thread in this reservation had DR0 installed. Only such a
    // reservation can have an owned #DB in flight at detach, so only it needs the
    // forced post-restore barrier; a pure run_stopped publication never arms.
    bool everArmed = false;
    // Only meaningful while the reservation is unused: proves the current failure
    // came from acquisition churn, so a fresh reservation is a safe retry.
    bool acquireRetryable = false;
    // Set by any churn-class error, regardless of phase. Lets the release drain
    // distinguish "the thread set moved under me" from a genuine fault.
    bool churnFailure = false;
    // True only while emptying the kernel queue immediately before detach. In
    // this window any owned (DR6.B0) single-step must be claimed, not forwarded.
    bool flushingBeforeDetach = false;
    size_t liveTerminalDischarged = 0;
    size_t disarmByRestore = 0;
    size_t disarmByVerified = 0;
    size_t disarmByExit = 0;
    size_t disarmByTerminalEvent = 0;
    size_t disarmByProcessExit = 0;
    size_t armedAtDetach = 0;
    size_t watchDrainThreadIndex = std::numeric_limits<size_t>::max();
    uint64_t releaseSequence = 0;
    DEBUG_EVENT event{};
    size_t eventThreadIndex = std::numeric_limits<size_t>::max();
    DWORD continuation = DBG_CONTINUE;
    DebugWatchSpec watch{};
    DWORD failureCode = ERROR_SUCCESS;
    std::string failureText;
    std::string callbackError;
    std::string replyError;

    explicit Impl(DebugProcessBinding value) : binding(std::move(value)), ops(*binding.ops) {
        published.sessionID = binding.sessionID;
        published.pid = binding.pid;
        published.phase = DebugPhase::Starting;
        published.workerAlive = true;
        hitList.reserve(kMaxHits);
        threads.reserve(32);
        files.reserve(32);
        views.reserve(32);
        capturedIndices.reserve(32);
        firstSnapshot.reserve(32);
        secondSnapshot.reserve(32);
        bootstrapThreads.reserve(8);
        armedTids.reserve(32);
        failureText.reserve(512);
        callbackError.reserve(512);
        replyError.reserve(512);
        published.error.reserve(512);
    }

    void* context() const noexcept { return ops.context.get(); }

    size_t opaque_debt() const noexcept {
        return ops.owned_handles ? ops.owned_handles(context()) : 0;
    }

    DWORD last_error(DWORD fallback = ERROR_GEN_FAILURE) const noexcept {
        DWORD error = ops.last_error(context());
        return error == ERROR_SUCCESS ? fallback : error;
    }

    void clear_error() noexcept {
        failureCode = ERROR_SUCCESS;
        failureText.clear();
    }

    void note_error(const char* text, DWORD code) noexcept {
        if (failureCode != ERROR_SUCCESS) return;
        failureCode = code == ERROR_SUCCESS ? ERROR_GEN_FAILURE : code;
        assign_error(&failureText, text);
    }

    void note_error(const std::string& text, DWORD code) noexcept {
        if (failureCode != ERROR_SUCCESS) return;
        failureCode = code == ERROR_SUCCESS ? ERROR_GEN_FAILURE : code;
        assign_error(&failureText, text);
    }

    // Mark an acquisition-time failure that is caused by ordinary thread churn or
    // event timing rather than by anything the caller could fix. This is the only
    // input to the facade's bounded fresh-reservation retry; it is never set once
    // a stopped-work callback has been invoked.
    void note_churn_error(const char* text, DWORD code) noexcept {
        churnFailure = true;
        if (phase == DebugPhase::Starting) acquireRetryable = true;
        note_error(text, code);
    }

    void note_churn_error(const std::string& text, DWORD code) noexcept {
        churnFailure = true;
        if (phase == DebugPhase::Starting) acquireRetryable = true;
        note_error(text, code);
    }

    bool fail(const char* text, DWORD code) {
        note_error(text, code);
        phase = DebugPhase::RecoveryPending;
        publish();
        return false;
    }

    void publish() {
        size_t suspensions = 0, restores = 0, handles = 0, queuedSteps = 0;
        for (const auto& thread : threads) {
            suspensions += thread.suspensionOwned;
            restores += thread.restorePending;
            handles += valid_handle(thread.handle);
            queuedSteps += thread.pendingWatchStep;
        }
        for (const auto& file : files) handles += valid_handle(file.handle);
        handles += opaque_debt();
        std::lock_guard lock(mutex);
        published.phase = phase;
        published.attached = attached;
        published.eventOutstanding = eventOutstanding;
        published.byteRecoveryPending = byteRecoveryPending;
        published.processExited = processExited;
        published.watchDrainPending = watchDrainPending;
        published.ownedSuspensions = suspensions;
        published.registerRestores = restores;
        published.queuedWatchEvents = queuedSteps;
        published.ownedHandles = handles;
        published.liveTerminalDischarged = liveTerminalDischarged;
        published.disarmByRestore = disarmByRestore;
        published.disarmByVerified = disarmByVerified;
        published.disarmByExit = disarmByExit;
        published.disarmByTerminalEvent = disarmByTerminalEvent;
        published.disarmByProcessExit = disarmByProcessExit;
        published.armedAtDetach = armedAtDetach;
        published.retryableAcquire = acquireRetryable;
        published.errorCode = failureCode;
        assign_error(&published.error, failureText);
    }

    DebugControllerStatus get_status() {
        std::lock_guard lock(mutex);
        return published;
    }

    Life process_life(bool report = true) {
        if (processExited) return Life::Exited;
        DWORD result = binding.wait_process(binding.processContext.get(), binding.process);
        if (result == WAIT_OBJECT_0) {
            processExited = true;
            for (auto& thread : threads) {
                if (thread.ownsDr0) ++disarmByProcessExit;
                thread.exited = true;
                thread.suspensionOwned = false;
                thread.restorePending = false;
                thread.armed = false;
                thread.ownsDr0 = false;
                thread.pendingWatchStep = false;
                thread.watchClearPending = false;
                thread.captureExitPending = false;
            }
            armedTids.clear();
            byteRecoveryPending = false;
            killPending = false;
            watchDrainPending = false;
            return Life::Exited;
        }
        if (result == WAIT_TIMEOUT) return Life::Running;
        DWORD error = result == WAIT_FAILED ? binding.process_error(binding.processContext.get()) : ERROR_INVALID_DATA;
        if (error == ERROR_SUCCESS) error = ERROR_GEN_FAILURE;
        if (report) note_error("Exact held-process liveness query failed", error);
        return Life::Unknown;
    }

    bool armed_tid(DWORD tid) const noexcept {
        for (const auto& item : armedTids) if (item.tid == tid) return true;
        return false;
    }

    void note_armed(DWORD tid, uintptr_t address) {
        for (auto& item : armedTids)
            if (item.tid == tid) { item.address = address; return; }
        armedTids.push_back(ArmedTid{tid, address});
    }

    void forget_armed(DWORD tid) noexcept {
        armedTids.erase(std::remove_if(armedTids.begin(), armedTids.end(),
                                        [tid](const ArmedTid& item) { return item.tid == tid; }),
                        armedTids.end());
    }

    void discharge_exit(Thread& thread) noexcept {
        forget_armed(thread.tid);
        if (thread.ownsDr0) ++disarmByExit;
        thread.exited = true;
        thread.suspensionOwned = false;
        thread.restorePending = false;
        thread.armed = false;
        thread.ownsDr0 = false;
        thread.pendingWatchStep = false;
        thread.watchClearPending = false;
        thread.captureExitPending = false;
    }

    Life thread_life(Thread& thread) {
        if (processExited) {
            discharge_exit(thread);
            return Life::Exited;
        }
        if (thread.exited) {
            // A sticky exit flag is never authority on its own. If we still hold
            // the handle and it is not signalled, this thread is alive and must
            // keep its DR0 obligation. Only a signalled handle (or a released
            // handle after proof) discharges owned debug state.
            if (!valid_handle(thread.handle)) {
                discharge_exit(thread);
                return Life::Exited;
            }
            const DWORD proof = ops.wait_thread(context(), thread.handle);
            if (proof == WAIT_OBJECT_0) {
                discharge_exit(thread);
                return Life::Exited;
            }
            if (proof != WAIT_TIMEOUT) {
                note_error("Exact held-thread exit proof query failed",
                           proof == WAIT_FAILED ? last_error() : ERROR_INVALID_DATA);
                return Life::Unknown;
            }
            thread.exited = false;
        }
        DWORD result = ops.wait_thread(context(), thread.handle);
        if (result == WAIT_OBJECT_0) {
            discharge_exit(thread);
            return Life::Exited;
        }
        if (result != WAIT_TIMEOUT) {
            note_error("Exact held-thread liveness query failed",
                       result == WAIT_FAILED ? last_error() : ERROR_INVALID_DATA);
            return Life::Unknown;
        }
        DWORD pid = ops.thread_pid(context(), thread.handle);
        if (!pid) {
            note_error("Owned thread process identity query failed", last_error());
            return Life::Unknown;
        }
        DWORD tid = ops.thread_id(context(), thread.handle);
        if (!tid) {
            note_error("Owned thread identity query failed", last_error());
            return Life::Unknown;
        }
        if (pid != binding.pid || tid != thread.tid) {
            note_error("Owned thread identity does not match the held process/thread", ERROR_INVALID_DATA);
            return Life::Unknown;
        }
        return Life::Running;
    }

    size_t find_thread(DWORD tid) const noexcept {
        for (size_t i = threads.size(); i != 0; --i)
            if (threads[i - 1].tid == tid && !threads[i - 1].exited) return i - 1;
        return threads.size();
    }

    bool open_thread(DWORD tid, size_t& index, bool created = false) {
        index = find_thread(tid);
        if (index != threads.size()) {
            auto& old = threads[index];
            if (valid_handle(old.handle)) {
                Life life = thread_life(old);
                if (life == Life::Unknown) return false;
                if (life == Life::Running) {
                    if (created && old.createEventObserved) {
                        note_error("Duplicate/reused live thread ID in CREATE_THREAD event", ERROR_INVALID_DATA);
                        return false;
                    }
                    if (created) old.createEventObserved = true;
                    return true;
                }
                index = threads.size();
            } else index = threads.size();
        }
        if (index == threads.size()) {
            threads.emplace_back();
            threads.back().tid = tid;
            index = threads.size() - 1;
        }
        auto& thread = threads[index];
        HANDLE handle = ops.open_thread(context(), tid);
        if (!valid_handle(handle)) {
            note_churn_error("OpenThread for an owned context handle failed", last_error());
            return false;
        }
        thread.handle = handle;
        thread.closeAttempt = 0;
        thread.createEventObserved = created;
        if (!thread.baselineValid) {
            const auto found = std::find_if(preAttachBaseline.begin(), preAttachBaseline.end(),
                                            [&](const DebugRegisterBaseline& value) { return value.tid == tid; });
            if (found != preAttachBaseline.end()) {
                thread.baseline = found->context;
                thread.baselineValid = true;
            }
        }
        return thread_life(thread) == Life::Running;
    }

    bool suspend(Thread& thread) {
        if (thread.suspensionOwned) return true;
        if (thread_life(thread) != Life::Running) return false;
        DWORD previous = ops.suspend_thread(context(), thread.handle);
        if (previous == DWORD(-1)) {
            const DWORD error = last_error();
            // A terminating thread rejects SuspendThread with one of three codes
            // while it is still tearing down: ACCESS_DENIED (STATUS_THREAD_IS_
            // TERMINATING), THREAD_NOT_IN_PROCESS, or INVALID_HANDLE (already
            // gone). Upstream debuggers treat all three as exit, not failure, and
            // must not poison the release. Prove death with a bounded wait on the
            // thread handle (a wait on the exit object, not a retry).
            const bool terminating =
                error == ERROR_ACCESS_DENIED || error == ERROR_THREAD_NOT_IN_PROCESS ||
                error == ERROR_INVALID_HANDLE;
            if (terminating && valid_handle(thread.handle)) {
                if (ops.wait_thread(context(), thread.handle) == WAIT_OBJECT_0) {
                    discharge_exit(thread);
                    return false;
                }
                // Not signalled yet: wait out the termination window, then treat
                // a signalled handle as exit discharge. Never record a failure
                // for ACCESS_DENIED; the obligation stays until proof of exit.
                const auto deadline = std::chrono::steady_clock::now() + kTerminatingWait;
                while (std::chrono::steady_clock::now() < deadline) {
                    if (ops.wait_thread(context(), thread.handle) == WAIT_OBJECT_0) {
                        discharge_exit(thread);
                        return false;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                // Still alive and unsuspendable: a genuine refusal, but not one
                // that should be blamed on the transient termination code itself.
                if (error == ERROR_INVALID_HANDLE && ops.close_handle) {
                    // The handle refers to a thread that no longer exists; there
                    // is no live thread left to arm, so discharge and drop it.
                    discharge_exit(thread);
                    if (ops.close_handle(context(), thread.handle)) thread.handle = nullptr;
                    return false;
                }
                DWORD exitCode = STILL_ACTIVE;
                const bool haveExit = ops.thread_exit_code && ops.thread_exit_code(context(), thread.handle, &exitCode);
                const bool signaled = ops.wait_thread(context(), thread.handle) == WAIT_OBJECT_0;
                note_churn_error("Thread remained unsuspendable after the termination window (suspend error " +
                                 std::to_string(error) + ", tid=" + std::to_string(thread.tid) +
                                 " armAttempted=" + (thread.armAttempted ? "1" : "0") +
                                 " ownsDr0=" + (thread.ownsDr0 ? "1" : "0") +
                                 " suspendOwned=" + (thread.suspensionOwned ? "1" : "0") +
                                 " signaled=" + (signaled ? "1" : "0") +
                                 " exitCode=" + (haveExit ? std::to_string(exitCode) : std::string("q")) + ")",
                                 ERROR_INVALID_STATE);
                return false;
            }
            // A signalled handle means exit regardless of the error code.
            if (valid_handle(thread.handle) && ops.wait_thread(context(), thread.handle) == WAIT_OBJECT_0) {
                discharge_exit(thread);
                return false;
            }
            note_error("SuspendThread failed", error);
            if (thread_life(thread) == Life::Running && ops.thread_exit_code &&
                (ops.native || ops.thread_exit_code != native_thread_exit_code)) {
                DWORD code = STILL_ACTIVE;
                if (ops.thread_exit_code(context(), thread.handle, &code) && code != STILL_ACTIVE) thread.captureExitPending = true;
            }
            return false;
        }
        thread.suspensionOwned = true;
        return true;
    }

    // A thread that is terminating can reject SuspendThread with ACCESS_DENIED
    // for a few microseconds before its handle signals. Wait for the proof of
    // exit (signaled handle or non-active exit code) and report it as exited;
    // a thread that stays alive and unsuspendable is a genuine refusal.
    bool suspend_or_exited(Thread& thread) {
        // A thread rejecting SuspendThread with ACCESS_DENIED while it terminates
        // is not an outstanding obligation once its handle signals. suspend()
        // records that transient error first-wins, so settle it here when exit is
        // proven; a thread that stays alive and unsuspendable keeps the error.
        const DWORD savedCode = failureCode;
        const std::string savedText = failureText;
        const bool savedRetryable = acquireRetryable;
        const auto settle_exit = [&]() {
            failureCode = savedCode;
            failureText = savedText;
            acquireRetryable = savedRetryable;
        };
        for (int attempt = 0; attempt < 6; ++attempt) {
            if (suspend(thread)) return true;
            if (thread.captureExitPending) {
                discharge_exit(thread);
                settle_exit();
                return false;
            }
            // A thread that rejects SuspendThread while terminating may not have
            // signalled its handle yet. A non-STILL_ACTIVE exit code is an
            // independent proof of death, so discharge the DR0 obligation without
            // waiting for the handle to become signalled.
            if (ops.thread_exit_code) {
                DWORD code = STILL_ACTIVE;
                if (ops.thread_exit_code(context(), thread.handle, &code) && code != STILL_ACTIVE) {
                    thread.captureExitPending = true;
                    discharge_exit(thread);
                    settle_exit();
                    return false;
                }
            }
            if (ops.wait_thread(context(), thread.handle) == WAIT_OBJECT_0) {
                discharge_exit(thread);
                settle_exit();
                return false;
            }
            if (thread_life(thread) == Life::Exited) {
                settle_exit();
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    bool capture(Thread& thread) {
        if (thread_life(thread) != Life::Running) return false;
        CONTEXT captured{};
        captured.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
        if (!ops.get_context(context(), thread.handle, &captured)) {
            note_churn_error("GetThreadContext(FULL | DEBUG_REGISTERS) failed", last_error());
            return false;
        }
        if ((captured.ContextFlags & (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)) !=
            (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)) {
            note_error("GetThreadContext returned incomplete context flags", ERROR_INVALID_DATA);
            return false;
        }
        // NOT a legality check on DR6 bits. Measure, do not assume: a freshly
        // created thread captured while still suspended reports Dr6=0 on this
        // platform (verified with a standalone probe), so "Dr6 must contain the
        // architectural 0xFFFF0FF0 base" would reject legitimate fresh contexts
        // and break every acquire. Validity of a disarm read is about *which
        // thread state* was read, not about the DR6 bit pattern.
        if (!instruction_pointer(captured) || !stack_pointer(captured)) {
            note_error("GetThreadContext returned unknown instruction/stack control state", ERROR_INVALID_DATA);
            return false;
        }
        thread.captured = captured;
        return true;
    }

    // Snapshot a bounded window at the hit RSP while the thread is stopped by
    // the debug event. Failure is evidence-free, never a hit refusal: the
    // register context is still valid and the UI shows zero stack words.
    void capture_hit_stack(DebugHit& hit) {
        hit.stackWords = 0;
        if (!ops.read_process || !binding.process || !stack_pointer(hit.context)) return;
        uint64_t words[DebugHit::kStackWords]{};
        if (!ops.read_process(context(), binding.process,
                              static_cast<uintptr_t>(stack_pointer(hit.context)),
                              words, sizeof(words)))
            return;
        for (size_t i = 0; i < DebugHit::kStackWords; ++i) hit.stack[i] = words[i];
        hit.stackWords = static_cast<uint8_t>(DebugHit::kStackWords);
    }

    bool snapshot(std::vector<DWORD>& tids) {
        if (process_life() != Life::Running) return false;
        tids.clear();
        if (!ops.snapshot_threads(context(), binding.pid, tids)) {
            note_error("Complete thread snapshot failed (including enumeration/close)", last_error());
            return false;
        }
        if (process_life() != Life::Running) return false;
        std::sort(tids.begin(), tids.end());
        if (tids.empty() || tids.front() == 0 || std::adjacent_find(tids.begin(), tids.end()) != tids.end()) {
            note_error("Thread snapshot is empty or contains duplicate/invalid thread IDs", ERROR_INVALID_DATA);
            return false;
        }
        return true;
    }

    bool capture_threads(bool releaseWatch = false) {
        if (!eventOutstanding || event.dwProcessId != binding.pid) {
            note_error("A genuine matching outstanding debug event is required", ERROR_INVALID_DATA);
            return false;
        }
        if (!snapshot(firstSnapshot)) return false;
        // All record/view/index storage is prepared before the first increment.
        threads.reserve(threads.size() + firstSnapshot.size());
        secondSnapshot.reserve(firstSnapshot.size());
        if (!releaseWatch) views.resize(firstSnapshot.size());
        capturedIndices.clear();
        capturedIndices.reserve(firstSnapshot.size());
        for (size_t i = 0; i < firstSnapshot.size(); ++i) {
            if (releaseWatch && event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT && event.dwThreadId == firstSnapshot[i]) continue;
            if (releaseWatch) {
                // Do not even open (and risk a churn failure on) a thread that has
                // no record or no DR0 obligation: it cannot carry our DR0.
                const size_t existing = find_thread(firstSnapshot[i]);
                if (existing == threads.size() ||
                    (!threads[existing].armAttempted && !threads[existing].ownsDr0 &&
                     !threads[existing].pendingWatchStep && !threads[existing].restorePending &&
                     !threads[existing].watchClearPending))
                    continue;
            }
            size_t index = 0;
            if (!open_thread(firstSnapshot[i], index)) return false;
            if (releaseWatch && threads[index].terminalContinued) continue;
            capturedIndices.push_back(index);
        }
        for (auto& thread : threads) {
            if (!valid_handle(thread.handle) || thread.exited) continue;
            if (releaseWatch && (terminal_thread(thread) || thread.terminalContinued)) {
                if (thread_life(thread) == Life::Unknown) return false;
                continue;
            }
            if (!std::binary_search(firstSnapshot.begin(), firstSnapshot.end(), thread.tid) &&
                thread_life(thread) != Life::Exited) {
                note_churn_error("Complete snapshot omitted an owned live thread", ERROR_INVALID_DATA);
                return false;
            }
        }
        for (size_t i = 0; i < capturedIndices.size(); ++i) {
            auto& thread = threads[capturedIndices[i]];
            if (releaseWatch && thread.captureExitPending) continue;
            // Release only has to quiesce threads that can still carry our DR0.
            // Debug registers are per-thread and are not inherited by a thread
            // created later (verified with a standalone probe), so a thread that
            // was never armed cannot raise an owned #DB. Skipping it *before* the
            // suspend attempt keeps a terminating, irrelevant thread from
            // recording a failure that would poison an otherwise complete release.
            if (releaseWatch && !thread.armAttempted && !thread.ownsDr0 && !thread.pendingWatchStep &&
                !thread.restorePending && !thread.watchClearPending) continue;
            if (!(releaseWatch ? suspend_or_exited(thread) : suspend(thread))) {
                if (releaseWatch) {
                    // A thread that provably exited cannot execute watched code
                    // again; and a thread we never armed cannot hold our DR0, so
                    // it never needs verification or restore in this drain.
                    if (thread.exited || thread.captureExitPending || thread_life(thread) == Life::Exited ||
                        !thread.armAttempted) continue;
                }
                return false;
            }
            if (!capture(thread)) {
                if (releaseWatch) {
                    const Life life = thread_life(thread);
                    if (life == Life::Exited) continue;
                    resume(thread); // Never retain an increment we cannot classify.
                }
                return false;
            }
            if (!releaseWatch) {
                views[i].tid = thread.tid;
                views[i].context = thread.captured;
            }
        }
        if (!snapshot(secondSnapshot)) return false;
        if (!releaseWatch) {
            if (firstSnapshot != secondSnapshot) {
                note_churn_error("Thread snapshots did not reconcile exactly while stopped", ERROR_INVALID_DATA);
                return false;
            }
        } else {
            // Churn is expected while releasing. A thread created after arming
            // cannot carry our DR0 (debug registers are per-thread), so only the
            // threads we actually armed must still be accounted for.
            for (auto& thread : threads) {
                if (!thread.armAttempted || thread.exited || !valid_handle(thread.handle) ||
                    terminal_thread(thread) || thread.terminalContinued) continue;
                if (!std::binary_search(secondSnapshot.begin(), secondSnapshot.end(), thread.tid) &&
                    thread_life(thread) != Life::Exited) {
                    note_error("An armed thread vanished without a confirmed exit during release", ERROR_INVALID_DATA);
                    return false;
                }
            }
        }
        for (size_t index : capturedIndices) {
            const auto life = thread_life(threads[index]);
            if (life != Life::Running && !(releaseWatch && life == Life::Exited)) return false;
            if (releaseWatch && threads[index].captureExitPending && life != Life::Exited) return false;
        }
        return process_life() == Life::Running;
    }

    bool valid_watch(DebugWatchSpec spec) {
        bool size = spec.size == 1 || spec.size == 2 || spec.size == 4;
#if defined(_M_X64) || defined(__x86_64__)
        size = size || spec.size == 8;
#endif
        if (!spec.address || !size || (spec.address & (static_cast<uintptr_t>(spec.size) - 1)) ||
            static_cast<uintptr_t>(spec.size) > std::numeric_limits<uintptr_t>::max() - spec.address) {
            note_error("Watch requires a nonzero aligned address and supported size", ERROR_INVALID_PARAMETER);
            return false;
        }
        return true;
    }

    bool arm(Thread& thread) {
        // The pre-attach baseline (not the attach-normalized capture) is the
        // thread's real original state. Start from it so untouched slots such as
        // a parent-seeded DR1-3 survive both arming and release.
        const CONTEXT& base = thread.baselineValid ? thread.baseline : thread.captured;
        if ((base.Dr7 & 3) != 0) {
            note_error("DR0 is already enabled; refusing to overwrite another watch", ERROR_BUSY);
            return false;
        }
        thread.original = base;
        thread.originalValid = true;
        CONTEXT armed = base;
        armed.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        const DWORD length = watch.size == 1 ? 0 : watch.size == 2 ? 1 : watch.size == 4 ? 3 : 2;
        armed.Dr0 = watch.address;
        armed.Dr6 &= ~decltype(armed.Dr6)(1);
        armed.Dr7 = (armed.Dr7 & ~decltype(armed.Dr7)(3 | (0xf << 16))) |
                    1 | (decltype(armed.Dr7)(watch.onWrite ? 1 : 3) << 16) |
                    (decltype(armed.Dr7)(length) << 18);
        // A failed SetThreadContext may have effects. Record the exact original
        // before the attempt, not only after the callback reports success.
        thread.restorePending = true;
        thread.armAttempted = true;
        thread.ownsDr0 = true;
        thread.verifiedDisarmed = false;
        everArmed = true;
        note_armed(thread.tid, watch.address);
        watchDrainPending = true;
        if (!ops.set_context(context(), thread.handle, &armed)) {
            note_error("SetThreadContext while arming DR0 failed", last_error());
            return false;
        }
        thread.armed = true;
        return true;
    }

    bool resume(Thread& thread) {
        if (!thread.suspensionOwned) return true;
        Life life = thread_life(thread);
        if (life == Life::Exited) return true;
        if (life == Life::Unknown) {
            // A failed liveness query is not proof the thread is gone, and it is
            // not a reason to drop the owned increment. Record it so callers
            // never surface an empty error for a refused/resumed barrier.
            note_error("Thread liveness is unknown while releasing an owned suspend increment", ERROR_INVALID_DATA);
            return false;
        }
        DWORD prior = ops.resume_thread(context(), thread.handle);
        if (prior == DWORD(-1)) {
            note_error("ResumeThread failed; the exact owned increment remains", last_error());
            return false;
        }
        thread.suspensionOwned = false;
        return true;
    }

    bool close_files() {
        bool complete = true;
        for (auto& file : files) {
            if (!valid_handle(file.handle)) continue;
            if (releasing && file.closeAttempt == releaseSequence) { complete = false; continue; }
            if (releasing) file.closeAttempt = releaseSequence;
            if (ops.close_handle(context(), file.handle)) file.handle = nullptr;
            else {
                DWORD code = last_error();
                note_error("Closing a debugger-owned event file failed", code);
                complete = false;
            }
        }
        size_t opaque = opaque_debt();
        if (releasing && opaqueCloseAttempted) return complete && opaque == 0;
        if (opaque == 0) return complete;
        if (releasing) opaqueCloseAttempted = true;
        if (!ops.release_owned_handles(context())) {
            DWORD code = last_error();
            note_error("Closing retained operation-table handles (including Toolhelp snapshots) failed", code);
            complete = false;
        }
        return complete;
    }

    bool close_threads() {
        bool complete = true;
        for (size_t index = 0; index < threads.size(); ++index) {
            auto& thread = threads[index];
            if (!valid_handle(thread.handle) || thread.restorePending || thread.ownsDr0 || thread.suspensionOwned ||
                thread.pendingWatchStep || thread.watchClearPending ||
                (watchDrainPending && thread.armAttempted && !processExitObserved && !processExited)) continue;
            if (!thread.exited && (bootstrapPending || breakPending) &&
                std::find(bootstrapThreads.begin(), bootstrapThreads.end(), index) != bootstrapThreads.end()) continue;
            if (releasing && thread.closeAttempt == releaseSequence) { complete = false; continue; }
            if (releasing) thread.closeAttempt = releaseSequence;
            if (ops.close_handle(context(), thread.handle)) thread.handle = nullptr;
            else {
                DWORD code = last_error();
                note_error("Closing an explicitly owned thread handle failed", code);
                complete = false;
            }
        }
        return complete;
    }

    bool wait_event(DWORD timeout, bool& timedOut) {
        timedOut = false;
        if (eventOutstanding) return true;
        files.reserve(files.size() + 1);
        DEBUG_EVENT incoming{};
        if (!ops.wait_event(context(), &incoming, timeout)) {
            DWORD code = last_error();
            if (code == ERROR_SEM_TIMEOUT || code == WAIT_TIMEOUT) timedOut = true;
            else note_error("WaitForDebugEvent failed (not a timeout)", code);
            return false;
        }
        event = incoming;
        eventThreadIndex = std::numeric_limits<size_t>::max();
        continuation = event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT ? DBG_EXCEPTION_NOT_HANDLED : DBG_CONTINUE;
        eventPrepared = false;
        eventModuleNotified = false;
        eventOutstanding = true;
        HANDLE file = event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT ? event.u.CreateProcessInfo.hFile :
                      event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT ? event.u.LoadDll.hFile : nullptr;
        if (valid_handle(file)) files.push_back(File{file});
        if (event.dwProcessId != binding.pid || event.dwThreadId == 0) {
            note_error("Debug event process/thread identity does not match the reservation", ERROR_INVALID_DATA);
            return false;
        }
        return true;
    }

    bool continue_event() {
        if (!eventOutstanding) return true;
        if (!ops.continue_event(context(), event.dwProcessId, event.dwThreadId, continuation)) {
            note_error("ContinueDebugEvent failed; the exact event/status remains outstanding", last_error());
            return false;
        }
        if (event.dwProcessId == binding.pid && (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT ||
            event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT)) {
            for (auto& thread : threads)
                if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT || event.dwThreadId == thread.tid)
                    thread.terminalContinued = true;
        }
        eventOutstanding = false;
        eventPrepared = false;
        return true;
    }

    bool track_bootstrap() {
        if ((!bootstrapPending && !breakPending) || event.dwDebugEventCode != CREATE_THREAD_DEBUG_EVENT ||
            reinterpret_cast<uintptr_t>(event.u.CreateThread.lpStartAddress) != binding.bootstrapStart) return true;
        for (size_t index : bootstrapThreads)
            if (threads[index].tid == event.dwThreadId && !threads[index].exited) return true;
        bootstrapThreads.reserve(bootstrapThreads.size() + 1);
        size_t index = 0;
        if (eventThreadIndex < threads.size()) {
            index = eventThreadIndex;
            if (!valid_handle(threads[index].handle)) {
                if (!open_thread(event.dwThreadId, index)) return false;
            } else if (thread_life(threads[index]) != Life::Running) return false;
        } else {
            bool opened = open_thread(event.dwThreadId, index, true);
            if (index < threads.size()) eventThreadIndex = index;
            if (!opened) return false;
        }
        bootstrapThreads.push_back(index);
        return true;
    }

    bool bootstrap_exception(bool& matched) {
        matched = false;
        if ((!bootstrapPending && !breakPending) || event.dwDebugEventCode != EXCEPTION_DEBUG_EVENT ||
            event.u.Exception.dwFirstChance != 1 ||
            event.u.Exception.ExceptionRecord.ExceptionCode != EXCEPTION_BREAKPOINT ||
            reinterpret_cast<uintptr_t>(event.u.Exception.ExceptionRecord.ExceptionAddress) != binding.bootstrapTrap)
            return true;
        for (size_t index : bootstrapThreads) {
            auto& thread = threads[index];
            if (thread.tid != event.dwThreadId || thread.exited) continue;
            Life life = thread_life(thread);
            if (life == Life::Unknown) return false;
            if (life != Life::Running) continue;
            continuation = DBG_CONTINUE;
            eventThreadIndex = index;
            bootstrapPending = false;
            breakPending = false;
            bootstrapThreads.clear();
            matched = true;
            return true;
        }
        return true;
    }

    bool watch_exception() {
        if (event.u.Exception.ExceptionRecord.ExceptionCode != EXCEPTION_SINGLE_STEP || event.u.Exception.dwFirstChance != 1) return true;
        const auto& record = event.u.Exception.ExceptionRecord;
        // ExceptionInformation[1] carries DR6 for a #DB; B0 proves our slot fired.
        const DWORD64 dr6Reported = record.NumberParameters == 2 ? record.ExceptionInformation[1] : 0;
        size_t index = find_thread(event.dwThreadId);
        if (index == threads.size()) {
            // The thread record may have been retired or reincarnated under a
            // reused TID. The armedTids registry survives that. During the
            // pre-detach flush the registry may already be cleared, but a B0
            // cause is still ours: acknowledge it instead of terminating the
            // target with STATUS_SINGLE_STEP. Anything else is forwarded.
            if ((dr6Reported & 1) && (armed_tid(event.dwThreadId) || watchDrainPending || flushingBeforeDetach)) {
                continuation = DBG_CONTINUE;
                eventPrepared = true;
            }
            return true;
        }
        auto& thread = threads[index];
        // A #DB can be queued for a thread we already disarmed, or for a new
        // incarnation reusing the TID. Only a thread we never armed and that is
        // not in the armedTids registry can be an application single-step.
        const bool ownedWindow = watchDrainPending || flushingBeforeDetach;
        if (!thread.armAttempted && !thread.pendingWatchStep && !armed_tid(thread.tid) && !ownedWindow) return true;
        if (!thread.armAttempted && !thread.pendingWatchStep) {
            // TID was armed earlier, or we are inside the drain/flush window; the
            // cause is still ours and forwarding it would kill the target.
            if (dr6Reported & 1) {
                continuation = DBG_CONTINUE;
                eventPrepared = true;
            }
            return true;
        }
        const bool draining = watchDrainPending && thread.armAttempted && !thread.armed;
        // "late" = a straggler arriving after the drain already completed. During
        // the drain the same owned cause is still a genuine recorded hit.
        const bool late = thread.armAttempted && !thread.armed && !thread.pendingWatchStep && !watchDrainPending;
        const bool retained = thread.pendingWatchStep;
        if (retained) {
            if (event.u.Exception.dwFirstChance != 1 ||
                reinterpret_cast<uintptr_t>(event.u.Exception.ExceptionRecord.ExceptionAddress) !=
                    instruction_pointer(thread.pendingStepContext)) {
                note_error("Queued watch exception does not match its retained stopped context", ERROR_INVALID_DATA);
                return false;
            }
            thread.captured = thread.pendingStepContext;
        } else if (!capture(thread)) return false;
        auto& captured = thread.captured;
        const DWORD length = watch.size == 1 ? 0 : watch.size == 2 ? 1 : watch.size == 4 ? 3 : 2;
        const DWORD control = (watch.onWrite ? 1u : 3u) | (length << 2);
        // B0 in the reported DR6 proves our slot fired even if the thread's
        // current DR0 was already restored to its original.
        const bool ownedCause = (captured.Dr6 & 1) || (dr6Reported & 1);
        const bool installedSlot = captured.Dr0 == watch.address && (captured.Dr7 & 3) == 1 &&
            ((captured.Dr7 >> 16) & 0xf) == control;
        if (!ownedCause) return true;
        if (!draining && !late && !installedSlot) return true;
        const bool originalSlot = captured.Dr0 == thread.original.Dr0 &&
            (captured.Dr7 & 0xf0003) == (thread.original.Dr7 & 0xf0003);
        if (draining && ((thread.original.Dr7 & 3) != 0 || (!originalSlot && !installedSlot))) {
            note_error("Late watch cause no longer matches the owned original/installed DR0", ERROR_INVALID_DATA);
            return false;
        }
        CONTEXT cleared = captured;
        cleared.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        cleared.Dr6 &= ~decltype(cleared.Dr6)(1);
        // Other B1-B3, BD, BS or BT causes belong to the target/another debugger,
        // but a late straggler on a thread we armed is our own; forwarding it
        // would terminate the target with STATUS_SINGLE_STEP.
        continuation = (!late && (captured.Dr6 & 0xe00e)) ? DBG_EXCEPTION_NOT_HANDLED : DBG_CONTINUE;
        eventPrepared = true; // A failed clear must not count this event again.
        thread.pendingWatchStep = false;
        // A late #DB was raised before our restore; it is our event to acknowledge
        // but not a live hit for this watch generation.
        if (!late) {
            const uintptr_t rip = instruction_pointer(captured);
            DebugHit fresh{rip, thread.tid, 1, captured};
            capture_hit_stack(fresh);
            std::lock_guard lock(mutex);
            auto hit = std::find_if(hitList.begin(), hitList.end(), [&](const DebugHit& value) {
                return value.rip == rip && value.tid == thread.tid;
            });
            if (hit != hitList.end()) {
                if (hit->count != std::numeric_limits<uint64_t>::max()) ++hit->count;
                hit->context = fresh.context;
                hit->stackWords = fresh.stackWords;
                for (size_t i = 0; i < DebugHit::kStackWords; ++i) hit->stack[i] = fresh.stack[i];
            } else if (hitList.size() < kMaxHits) {
                hitList.push_back(fresh);
            }
        }
        // The original registers were already restored. This exception was
        // raised before that restore and must still be acknowledged before detach.
        if (retained) return true;
        thread.watchClearContext = cleared;
        thread.watchClearPending = true;
        if (!ops.set_context(context(), thread.handle, &cleared)) {
            note_error("SetThreadContext clearing only owned DR6.B0 failed", last_error());
            return false;
        }
        thread.watchClearPending = false;
        return true;
    }

    bool prepare_event(bool stopping, bool& matched) {
        matched = false;
        if (eventPrepared) return true;
        if (event.dwProcessId != binding.pid || !event.dwThreadId) {
            note_error("Debug event process/thread identity does not match the reservation", ERROR_INVALID_DATA);
            return false;
        }
        if (!track_bootstrap() || !bootstrap_exception(matched)) return false;
        if (binding.module_changed && !eventModuleNotified && !bootstrapPending &&
            (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT || event.dwDebugEventCode == UNLOAD_DLL_DEBUG_EVENT)) {
            eventModuleNotified = true;
            binding.module_changed(binding.moduleContext);
        }
        if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) processExitObserved = true;
        if (event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT) {
            size_t index = find_thread(event.dwThreadId);
            if (index != threads.size() && valid_handle(threads[index].handle)) {
                eventPrepared = true;
                if (thread_life(threads[index]) == Life::Unknown) return false;
            }
        }
        if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT && !matched && !watch_exception()) return false;
        if (!stopping && phase == DebugPhase::Watching && event.dwDebugEventCode == CREATE_THREAD_DEBUG_EVENT) {
            size_t index = 0;
            if (!open_thread(event.dwThreadId, index, true)) return false;
            eventPrepared = true;
            auto& thread = threads[index];
            // A CREATE_THREAD can already be represented by the complete stopped
            // snapshot before its queued event is delivered. Do not re-arm it or
            // recapture our installed registers as that thread's original state.
            if (!thread.armed && (!suspend(thread) || !capture(thread) || !arm(thread) || !resume(thread))) return false;
        }
        eventPrepared = true;
        return true;
    }

    bool pump_bootstrap(bool stopping) {
        const auto deadline = std::chrono::steady_clock::now() + kAcquireTimeout;
        while (bootstrapPending || breakPending) {
            if (process_life() != Life::Running) return false;
            bool timedOut = false;
            if (!wait_event(kPollMilliseconds, timedOut)) {
                if (!timedOut) return false;
                if (std::chrono::steady_clock::now() >= deadline) {
                    note_churn_error("Timed out awaiting an independently identified debugger bootstrap event", ERROR_SEM_TIMEOUT);
                    return false;
                }
                continue;
            }
            bool matched = false;
            if (!prepare_event(stopping, matched)) return false;
            if (matched) return true; // The verified real exception stays held.
            if (processExitObserved) {
                note_error("Target exited during debugger acquisition", ERROR_PROCESS_ABORTED);
                return false;
            }
            bool filesClosed = close_files();
            if ((!filesClosed && !stopping) || !continue_event()) return false;
            if (process_life() != Life::Running) return false;
        }
        return eventOutstanding;
    }

    bool acquire_initial(bool captureBaseline = false) {
        acquireRetryable = false;
        if (process_life() != Life::Running) {
            note_error("Target is not a confirmed live held process", ERROR_PROCESS_ABORTED);
            phase = DebugPhase::RecoveryPending;
            if (processExited) release();
            else if (!attached) finish();
            return false;
        }
        // Snapshot every thread's debug registers before attach. DebugActiveProcess
        // can normalize inactive DR0-DR3, so this pre-acquisition baseline is the
        // only honest restore source. Tables without the capability skip this and
        // keep post-attach semantics rather than claim false preservation.
        preAttachBaseline.clear();
        if (captureBaseline && ops.baseline_registers) {
            std::vector<DebugRegisterBaseline> baseline;
            std::string baselineError;
            bool captured = false;
            try { captured = ops.baseline_registers(context(), binding.pid, baseline, baselineError); }
            catch (...) { captured = false; baselineError = "baseline callback threw"; }
            if (!captured) {
                note_error("pre-attach debug-register baseline failed: " + baselineError, ERROR_INVALID_DATA);
                phase = DebugPhase::RecoveryPending;
                finish(); // Nothing has been acquired remotely yet.
                return false;
            }
            preAttachBaseline = std::move(baseline);
        }
        if (!ops.attach(context(), binding.pid)) {
            note_error("DebugActiveProcess failed", last_error());
            finish();
            return false;
        }
        attached = true;
        killPending = true;
        bootstrapPending = true;
        bool killSafe = ops.kill_on_exit(context(), FALSE) != FALSE;
        if (killSafe) killPending = false;
        else note_error("DebugSetProcessKillOnExit(FALSE) failed", last_error());
        Life afterAttach = process_life();
        if (!killSafe || afterAttach != Life::Running || !pump_bootstrap(false) || !capture_threads()) {
            phase = DebugPhase::RecoveryPending;
            publish();
            return false;
        }
        phase = DebugPhase::Stopped;
        publish();
        return true;
    }

    bool has_restores() const noexcept {
        return std::any_of(threads.begin(), threads.end(), [](const Thread& thread) {
            return thread.watchClearPending || thread.restorePending || thread.ownsDr0;
        });
    }

    // Writes still to perform. Distinct from has_restores(): ownsDr0 is a
    // verification obligation, not a pending write, and the drain is what
    // resolves it, so the drain must be allowed to start while ownsDr0 is set.
    bool has_pending_restore_writes() const noexcept {
        return std::any_of(threads.begin(), threads.end(), [](const Thread& thread) {
            return thread.watchClearPending || thread.restorePending;
        });
    }

    bool has_pending_watch_steps() const noexcept {
        return std::any_of(threads.begin(), threads.end(), [](const Thread& thread) { return thread.pendingWatchStep; });
    }

    bool ensure_release_barrier() {
        if (eventOutstanding) return true;
        if (!attached || processExited || processExitObserved) return !has_restores() && !byteRecoveryPending;
        if (bootstrapPending || breakPending) return pump_bootstrap(true);
        if (!ops.break_process(context(), binding.process)) {
            note_error("DebugBreakProcess failed while acquiring a real release barrier", last_error());
            return false;
        }
        breakPending = true;
        if (process_life() != Life::Running) return false;
        return pump_bootstrap(true);
    }

    void recover_bytes() {
        if (!byteRecoveryPending || processExited) return;
        if (!eventOutstanding || event.dwProcessId != binding.pid || !recovery) {
            note_error("Unsafe bytes require the pre-registered recovery under the original stop", ERROR_INVALID_STATE);
            return;
        }
        callbackError.clear();
        try {
            if (recovery(views, callbackError) == DebugWorkResult::Complete) byteRecoveryPending = false;
            else note_error(callbackError.empty() ? "Byte recovery did not verify Complete" : callbackError,
                            ERROR_INVALID_DATA);
        } catch (const std::bad_alloc&) {
            note_error("Byte recovery threw an allocation exception; the barrier remains held", ERROR_NOT_ENOUGH_MEMORY);
        } catch (...) {
            note_error("Byte recovery threw; the barrier remains held", ERROR_UNHANDLED_EXCEPTION);
        }
    }

    void restore_registers() {
        for (auto& thread : threads) {
            if (thread.watchClearPending && thread_life(thread) == Life::Running) {
                if (!eventOutstanding || event.dwThreadId != thread.tid || !eventPrepared) {
                    note_error("Queued watch clear requires its exact classified event", ERROR_INVALID_STATE);
                    continue;
                }
                if (!ops.set_context(context(), thread.handle, &thread.watchClearContext)) {
                    note_error("Retrying the exact queued watch clear failed", last_error());
                    continue;
                }
                thread.watchClearPending = false;
            }
            if (!thread.restorePending) continue;
            // Do not erase an unclassified single-step's evidence before a
            // failed GetThreadContext can be retried under this same event.
            if (eventOutstanding && !eventPrepared && event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT &&
                event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP &&
                event.dwThreadId == thread.tid && thread.armed && !processExited) continue;
            Life life = thread_life(thread);
            if (life != Life::Running) continue;
            if (terminal_thread(thread)) {
                // The exact current EXIT/EXIT_THREAD event proves this thread can
                // never execute our code again; discharge its remote obligation.
                if (thread.ownsDr0) ++disarmByTerminalEvent;
                thread.restorePending = false;
                thread.armed = false;
                thread.ownsDr0 = false;
                continue;
            }
            if (thread.terminalContinued) {
                // terminalContinued is keyed by a reusable numeric TID and must
                // never be the sole authority that a thread is gone. Only its
                // own signalled handle discharges; otherwise fall through and
                // restore the live thread instead of detaching while armed.
                const DWORD proof = ops.wait_thread(context(), thread.handle);
                if (proof == WAIT_OBJECT_0) {
                    discharge_exit(thread);
                    continue;
                }
                if (proof != WAIT_TIMEOUT) {
                    note_error("Sticky terminal thread liveness proof failed", ERROR_INVALID_DATA);
                    continue;
                }
                if (thread.armAttempted) ++liveTerminalDischarged;
            }
            if ((!eventOutstanding && !thread.suspensionOwned) || !thread.originalValid) {
                note_error("Original debug registers require a retained real stop", ERROR_INVALID_STATE);
                continue;
            }
            if (!capture(thread)) continue;
            // DR6.B0 is the authoritative provenance of our DR0: B1-B3, BD, BS
            // and BT belong to someone else. The cause can still be visible
            // after the slot itself was restored (a #DB raised before SetThread-
            // Context but queued by the kernel afterwards), so the installed-slot
            // test alone would drop a live kernel event and let it terminate the
            // target with STATUS_SINGLE_STEP once the debugger detaches. Retain
            // the stopped context and wait for that event to be classified.
            if (thread.armAttempted && (thread.captured.Dr6 & 1) && !thread.pendingWatchStep) {
                thread.pendingStepContext = thread.captured;
                thread.pendingWatchStep = true;
            }
            CONTEXT restored = thread.original;
            restored.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (ops.set_context(context(), thread.handle, &restored)) {
                // The write returned success, but a callback return is not proof
                // that the far thread's registers changed. ownsDr0 (and the
                // armedTids backstop) stays set until an authoritative read-back
                // under the drain barrier, or proven death. This is the line that
                // previously let a live armed thread survive to detach.
                thread.restorePending = false;
                thread.armed = false;
            } else {
                note_error("Restoring original debug registers failed", last_error());
            }
        }
    }

    bool terminal_thread(const Thread& thread) const noexcept {
        return eventOutstanding && event.dwProcessId == binding.pid &&
            (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT ||
             (event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT && event.dwThreadId == thread.tid));
    }

    bool terminal_can_continue() {
        if (!eventOutstanding || event.dwProcessId != binding.pid || byteRecoveryPending) return false;
        if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) return true;
        if (event.dwDebugEventCode != EXIT_THREAD_DEBUG_EVENT) return false;
        // EXIT_THREAD cannot execute again, but Continue releases the process
        // barrier for the other threads. Keep each other unsafe DR owner stopped.
        for (auto& thread : threads) {
            if (!thread.restorePending || thread.exited || thread.terminalContinued || terminal_thread(thread) ||
                thread.suspensionOwned) continue;
            if (!suspend(thread)) return false;
        }
        return true;
    }

    void reap_terminal_threads() {
        for (auto& thread : threads)
            if (thread.terminalContinued && !thread.exited && valid_handle(thread.handle)) thread_life(thread);
    }

    // Read back one live thread's registers and decide whether its owned DR0 is
    // actually gone. This is the ONLY place that may clear ownsDr0 besides proof
    // of death; a set_context return value is never sufficient.
    bool readback_disarmed(Thread& thread) {
        // Callers hold a real stop for this thread (the drain runs under a
        // barrier). A read on a running thread can return a zeroed snapshot, so
        // this must only be called while the thread is stopped; the drain path
        // guarantees that by capturing under the barrier before verifying.
        if (!capture(thread)) return false;
        const auto& current = thread.captured;
        const auto& original = thread.original;
        // Our slot must be off and its cause cleared; every non-owned bit must
        // match the original exactly. Do not demand bit-for-bit DR7 equality
        // against a possibly different capture point (reserved/BD/BS bits are
        // not ours to police); demanding it refuses healthy restores forever.
        const bool slotClear = current.Dr0 == original.Dr0 && (current.Dr7 & 3) == (original.Dr7 & 3) &&
            (current.Dr7 & DWORD64(0xf0000)) == (original.Dr7 & DWORD64(0xf0000));
        const bool nonOwnedPreserved = (dr7_key(current.Dr7) & ~DWORD64(0xf0003)) ==
            (dr7_key(original.Dr7) & ~DWORD64(0xf0003));
        const bool causeClear = (current.Dr6 & 1) == 0;
        if (slotClear && nonOwnedPreserved && causeClear) {
            if (thread.ownsDr0) ++disarmByVerified;
            thread.restorePending = false;
            thread.armed = false;
            thread.ownsDr0 = false;
            thread.verifiedDisarmed = true;
            return true;
        }
        return false;
    }

    // Authoritative snapshot taken inside the barrier: thread.captured has just
    // been refreshed by a real GetThreadContext, so this is current hardware
    // state, not a cache. Env-gated; appends one line per armed/owned thread.
    void diag_verify(const Thread& thread) {
        if (GetEnvironmentVariableW(L"HX_DEBUG_DETACH_DUMP", nullptr, 0) == 0) return;
        wchar_t temp[MAX_PATH]{};
        const DWORD len = GetTempPathW(MAX_PATH, temp);
        if (!len || len >= MAX_PATH) return;
        wchar_t path[MAX_PATH]{};
        if (swprintf_s(path, L"%shx_ctrl_detach_%lu.log", temp, GetCurrentProcessId()) < 0) return;
        HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        const CONTEXT& c = thread.captured;
        const CONTEXT& o = thread.original;
        char line[512]{};
        int written = std::snprintf(line, sizeof(line),
            "  verify childPid=%lu tid=%lu suspOwned=%d eventHeld=%d ownsDr0=%d verified=%d "
            "cur(dr0=%llx dr7=%llx dr6=%llx) orig(dr0=%llx dr7=%llx dr6=%llx)\n",
            binding.pid, thread.tid, thread.suspensionOwned ? 1 : 0, eventOutstanding ? 1 : 0,
            thread.ownsDr0 ? 1 : 0, thread.verifiedDisarmed ? 1 : 0,
            (unsigned long long)c.Dr0, (unsigned long long)c.Dr7, (unsigned long long)c.Dr6,
            (unsigned long long)o.Dr0, (unsigned long long)o.Dr7, (unsigned long long)o.Dr6);
        DWORD wrote = 0;
        if (written > 0) WriteFile(file, line, static_cast<DWORD>(written), &wrote, nullptr);
        CloseHandle(file);
    }

    bool verify_disarmed_threads(bool& changed) {
        changed = false;
        for (auto& thread : threads) {
            if (!(thread.armAttempted || thread.ownsDr0) || !valid_handle(thread.handle) ||
                terminal_thread(thread)) continue;
            // Do not trust a sticky exited flag here: thread_life re-proves death
            // from the signalled handle and un-sticks a live record so its real
            // registers are verified before ownership can clear.
            const Life life = thread_life(thread);
            if (life == Life::Exited) continue;
            if (life != Life::Running) return false;
            if (!capture(thread)) return false;
            diag_verify(thread);
            const auto& current = thread.captured;
            const auto& original = thread.original;
            if (current.Dr1 != original.Dr1 || current.Dr2 != original.Dr2 || current.Dr3 != original.Dr3 ||
                (dr7_key(current.Dr7) & ~DWORD64(0xf0003)) != (dr7_key(original.Dr7) & ~DWORD64(0xf0003)) ||
                (current.Dr0 != original.Dr0 && current.Dr0 != watch.address)) {
                note_error("Unowned debug-register state changed during watch release: tid=" + std::to_string(thread.tid) +
                    " cur(dr0=" + std::to_string(current.Dr0) + " dr1=" + std::to_string(current.Dr1) +
                    " dr2=" + std::to_string(current.Dr2) + " dr3=" + std::to_string(current.Dr3) +
                    " dr7=" + std::to_string(current.Dr7) + ") orig(dr0=" + std::to_string(original.Dr0) +
                    " dr1=" + std::to_string(original.Dr1) + " dr2=" + std::to_string(original.Dr2) +
                    " dr3=" + std::to_string(original.Dr3) + " dr7=" + std::to_string(original.Dr7) +
                    ") baseline=" + (thread.baselineValid ? "1" : "0"), ERROR_INVALID_DATA);
                return false;
            }
            if (current.Dr0 != original.Dr0 || current.Dr6 != original.Dr6 ||
                dr7_key(current.Dr7) != dr7_key(original.Dr7)) {
                thread.restorePending = true;
                thread.ownsDr0 = true;
                changed = true;
            } else if (!readback_disarmed(thread)) {
                // Already original on the first read: readback_disarmed clears
                // ownership. If it somehow does not match, treat as a restore.
                thread.restorePending = true;
                thread.ownsDr0 = true;
                changed = true;
            }
        }
        if (changed) {
            restore_registers();
            // Authoritative confirmation pass: clear ownsDr0 only where a live
            // thread now reads back its exact original debug registers. This is
            // what lets the drain terminate without ever trusting a write return.
            for (auto& thread : threads) {
                if (!(thread.armAttempted || thread.ownsDr0) || !valid_handle(thread.handle) ||
                    thread.restorePending || terminal_thread(thread)) continue;
                const Life life = thread_life(thread);
                if (life != Life::Running) continue;
                if (!readback_disarmed(thread)) changed = true;
            }
        }
        return !has_restores();
    }

    // Final pre-detach bookkeeping proof. The authoritative register read-back
    // happens under the drain barrier (verify_disarmed_threads); here we only
    // prove no record can still own DR0 and that every "exited" record is backed
    // by its own signalled handle rather than a sticky flag. Any doubt refuses
    // the detach and keeps owned debt for an explicit retry.
    // Env-gated forensic dump at the exact detach decision point: which TIDs the
    // armedTids registry still holds, their handles' wait state, and every thread
    // record's ownership flags. Used to attribute a surviving late #DB without
    // changing behaviour.
    void diag_dump(const char* where) {
        if (GetEnvironmentVariableW(L"HX_DEBUG_DETACH_DUMP", nullptr, 0) == 0) return;
        wchar_t temp[MAX_PATH]{};
        const DWORD len = GetTempPathW(MAX_PATH, temp);
        if (!len || len >= MAX_PATH) return;
        wchar_t path[MAX_PATH]{};
        if (swprintf_s(path, L"%shx_ctrl_detach_%lu.log", temp, GetCurrentProcessId()) < 0) return;
        // OPEN_ALWAYS (not CREATE_ALWAYS) so successive dump points append into
        // one file per parent; CREATE_ALWAYS silently discarded all but the last.
        HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        char line[1024]{};
        int written = std::snprintf(line, sizeof(line), "== %s childPid=%lu armedTids=%zu dispute=%lu ==\n",
                                    where, binding.pid, armedTids.size(), (unsigned long)failureCode);
        DWORD wrote = 0;
        if (written > 0) WriteFile(file, line, static_cast<DWORD>(written), &wrote, nullptr);
        for (const auto& item : armedTids) {
            written = std::snprintf(line, sizeof(line), "  armed tid=%lu addr=%llx\n", item.tid,
                                    static_cast<unsigned long long>(item.address));
            if (written > 0) WriteFile(file, line, static_cast<DWORD>(written), &wrote, nullptr);
        }
        for (const auto& thread : threads) {
            DWORD wait = valid_handle(thread.handle) ? ops.wait_thread(context(), thread.handle) : 0xFFFFFFFF;
            // No remote GetThreadContext here: the fault-injection bridge forbids
            // reading a thread without a held event or an owned increment, and an
            // observer must not perturb the invariant it is measuring.
            const CONTEXT& last = thread.captured;
            written = std::snprintf(line, sizeof(line),
                "  thread tid=%lu handle=%d wait=%lu exited=%d armed=%d ownsDr0=%d restorePending=%d terminalContinued=%d armAttempted=%d origValid=%d "
                "last(dr0=%llx dr7=%llx dr6=%llx) orig(dr0=%llx dr7=%llx dr6=%llx)\n",
                thread.tid, valid_handle(thread.handle) ? 1 : 0, wait, thread.exited ? 1 : 0, thread.armed ? 1 : 0,
                thread.ownsDr0 ? 1 : 0, thread.restorePending ? 1 : 0, thread.terminalContinued ? 1 : 0,
                thread.armAttempted ? 1 : 0, thread.originalValid ? 1 : 0,
                (unsigned long long)last.Dr0, (unsigned long long)last.Dr7, (unsigned long long)last.Dr6,
                (unsigned long long)thread.original.Dr0, (unsigned long long)thread.original.Dr7,
                (unsigned long long)thread.original.Dr6);
            if (written > 0) WriteFile(file, line, static_cast<DWORD>(written), &wrote, nullptr);
        }
        CloseHandle(file);
    }

    bool prove_release_before_detach(std::string& why) const {
        if (!armedTids.empty()) {
            why = "armed DR0 ownership survives release: tid=" + std::to_string(armedTids.front().tid) +
                " (count=" + std::to_string(armedTids.size()) + ")";
            return false;
        }
        for (const auto& thread : threads) {
            const bool owned = thread.ownsDr0 || thread.restorePending;
            if (!owned) continue;
            if (thread.exited) {
                if (valid_handle(thread.handle) &&
                    ops.wait_thread(context(), thread.handle) == WAIT_TIMEOUT) {
                    why = "sticky exit flag on a still-live owned thread: tid=" + std::to_string(thread.tid);
                    return false;
                }
                continue;
            }
            if (thread.verifiedDisarmed) continue;
            why = "owned debug state not proven released before detach: tid=" + std::to_string(thread.tid) +
                " armed=" + (thread.armed ? "1" : "0") + " ownsDr0=" + (thread.ownsDr0 ? "1" : "0") +
                " restorePending=" + (thread.restorePending ? "1" : "0") +
                " verified=" + (thread.verifiedDisarmed ? "1" : "0") +
                " handle=" + (valid_handle(thread.handle) ? "live" : "closed");
            return false;
        }
        return true;
    }

    bool resume_all_restored() {
        for (auto& thread : threads) {
            if (thread.exited || thread.restorePending || terminal_thread(thread) || thread.terminalContinued) continue;
            if (!resume(thread)) return false;
        }
        return true;
    }

    // owned thread against its original debug registers, release the barrier, and
    // require the independent debugger-break thread to actually return and exit.
    // Queued hardware single-steps raised before the restore are classified and
    // acknowledged in between. Remote debt is never released on a guessed event.
    bool drain_watch_events() {
        if (!watchDrainPending || processExited) return true;
        // Start once the writes are done; ownsDr0 is resolved *by* this drain.
        if (has_pending_restore_writes() || byteRecoveryPending || !attached) return false;
        const auto deadline = std::chrono::steady_clock::now() + kAcquireTimeout;
        if (eventOutstanding) {
            bool matched = false;
            if (!prepare_event(true, matched) || !close_files() || !continue_event()) return false;
        }
        if (!breakPending && !bootstrapPending) {
            if (!ops.break_process(context(), binding.process)) {
                note_error("DebugBreakProcess failed during post-disarm event drain", last_error());
                return false;
            }
            breakPending = true;
        }
        if (!pump_bootstrap(true)) return false;
        // From here every exit path must release the increments this drain owns.
        // Restored threads are resumed by the guard; a still-pending restore keeps
        // its increment and remains explicit recovery debt instead of a leak.
        struct ResumeGuard {
            Impl* self;
            ~ResumeGuard() noexcept {
                try { self->resume_all_restored(); } catch (...) {}
            }
        } resumeGuard{this};
        // A thread that cannot be captured/exited mid-drain retains the barrier
        // and debt; an explicit Retry re-enters here. Never guess a terminal event.
        // A churn failure can be an armed thread in mid-termination whose own
        // EXIT_THREAD is still queued behind the barrier we hold — its handle
        // cannot signal until that event is drained. Continue and re-barrier a
        // bounded number of times so the terminating thread either signals or
        // becomes suspensible; a non-churn failure still returns immediately.
        const DWORD savedCode = failureCode;
        const std::string savedText = failureText;
        for (size_t captureAttempt = 1;; ++captureAttempt) {
            churnFailure = false;
            failureCode = ERROR_SUCCESS;
            failureText.clear();
            if (capture_threads(true)) break;
            if (!churnFailure) return false; // A genuine (non-churn) refusal keeps its own error.
            if (captureAttempt >= kMaxQuiesceCycles) {
                failureCode = ERROR_INVALID_STATE;
                assign_error(&failureText, "Release drain could not capture a stable armed thread set");
                return false;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                failureCode = ERROR_SEM_TIMEOUT;
                assign_error(&failureText, "Release drain timed out reconciling a churning armed thread set");
                return false;
            }
            for (auto& thread : threads)
                if (!thread.restorePending && !terminal_thread(thread) && !thread.terminalContinued) resume(thread);
            if (eventOutstanding) {
                bool matched = false;
                if (!prepare_event(true, matched) || !close_files() || !continue_event()) return false;
            }
            if (!ops.break_process || !ops.break_process(context(), binding.process)) {
                failureCode = last_error();
                assign_error(&failureText, "DebugBreakProcess failed while re-barriering a churn retry");
                return false;
            }
            breakPending = true;
            if (!pump_bootstrap(true)) return false;
        }
        // Successful capture: restore any error that predated the drain, so a
        // churn retry does not silently clear a genuine earlier failure.
        failureCode = savedCode;
        assign_error(&failureText, savedText);
        diag_dump("drain-pre-verify");
        bool changed = false;
        if (!verify_disarmed_threads(changed)) { diag_dump("drain-verify-failed"); return false; }
        // Every drain attempt stops through a fresh DebugBreakProcess barrier,
        // so bind the acknowledgement to that barrier's exact held thread.
        watchDrainThreadIndex = eventThreadIndex;
        if (watchDrainThreadIndex >= threads.size() || !valid_handle(threads[watchDrainThreadIndex].handle)) {
            note_error("Post-disarm acknowledgement lost its independently held thread identity", ERROR_INVALID_STATE);
            return false;
        }
        const DWORD sentinelTid = threads[watchDrainThreadIndex].tid;
        // The sentinel's EXIT_THREAD proves the handled break returned. Its event
        // can arrive while a restore is still pending, so completion is a separate
        // condition re-evaluated on every pass, not tied to that single event.
        bool sentinelReturned = false;
        for (;;) {
            if (sentinelReturned && !has_restores() && !has_pending_watch_steps()) {
                // Every armed thread is verified restored or proven dead under
                // this barrier; no live thread can raise our DR0 any more.
                armedTids.clear();
                watchDrainPending = false;
                watchDrainThreadIndex = std::numeric_limits<size_t>::max();
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                auto& s = threads[watchDrainThreadIndex];
                note_error("Timed out awaiting the exact post-disarm debugger thread acknowledgement", ERROR_SEM_TIMEOUT);
                return false;
            }
            if (!resume_all_restored()) return false;
            if (!close_files() || !continue_event()) return false;
            bool timedOut = false;
            const bool gotEvent = wait_event(kPollMilliseconds, timedOut);
            if (!gotEvent && !timedOut) return false;
            bool sentinelGone = false;
            if (gotEvent) {
                bool matched = false;
                if (!prepare_event(true, matched)) return false;
                sentinelGone = event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT && event.dwThreadId == sentinelTid;
            } else {
                // The sentinel's exit may have been consumed while draining an
                // unrelated churn event. Its own held handle still proves return.
                sentinelGone = thread_life(threads[watchDrainThreadIndex]) == Life::Exited;
            }
            if (!sentinelGone) continue;
            sentinelReturned = true;
            // Consume any queued owned #DBs raised before the restore, then let
            // the top of the loop decide completion.
            restore_registers();
            bool stillChanged = false;
            if (!verify_disarmed_threads(stillChanged)) return false;
        }
    }

    bool is_owned_db() const noexcept {
        return event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT &&
            event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP &&
            ((event.u.Exception.ExceptionRecord.NumberParameters == 2 &&
              (event.u.Exception.ExceptionRecord.ExceptionInformation[1] & 1)) ||
             armed_tid(event.dwThreadId));
    }

    // Immediately before DebugActiveProcessStop, drain the kernel debug-event
    // queue and detach only after a full drain cycle observes ZERO owned #DBs.
    // A queued owned #DB that survives detach is delivered to a process with no
    // debugger and terminates it with STATUS_SINGLE_STEP; continuing every
    // queued event while still attached claims it instead. This is the upstream
    // fix for exactly this crash (LLVM #115712: DebugActiveProcessStop after
    // ContinueDebugEvent; GDB: the kernel can re-report a pre-detach exception
    // after the sentinel's EXIT_THREAD, so one drain is not proof). It does not
    // depend on verifiedDisarmed — it counts what is actually delivered. After
    // disarm no new owned #DB can be generated, so this terminates; the cap is a
    // proof bound and fails closed, never a timeout.
    bool flush_before_detach() {
        if (!attached || processExited || processExitObserved) return true;
        flushingBeforeDetach = true;
        struct Scope {
            bool& flag;
            ~Scope() { flag = false; }
        } scope{flushingBeforeDetach};

        // Drain whatever is already posted without blocking. Returns false on a
        // hard event error; `owned` counts owned #DBs consumed.
        auto drain_queued = [&](size_t& owned) -> bool {
            const auto deadline = std::chrono::steady_clock::now() + kAcquireTimeout;
            for (;;) {
                if (eventOutstanding) {
                    if (is_owned_db()) ++owned;
                    bool matched = false;
                    if (!prepare_event(true, matched) || !close_files() || !continue_event()) return false;
                    continue;
                }
                bool timedOut = false;
                if (!wait_event(0, timedOut)) return timedOut; // timedOut == empty queue
                if (std::chrono::steady_clock::now() >= deadline) {
                    note_error("Debug event queue did not drain before detach", ERROR_SEM_TIMEOUT);
                    return false;
                }
            }
        };

        // A zero-timeout poll can miss a #DB that was generated before disarm but
        // not yet posted. A forced break barrier (DebugBreakProcess -> the target
        // executes DbgBreakPoint) is delivered *after* any exception generated
        // earlier, so a barrier followed by an empty drain proves the queue is
        // quiescent. This is GDB's windows-nat approach and is strictly stronger
        // than polling alone. A reservation that never armed DR0 has no owned #DB
        // to flush, and a table without break_process keeps the polling path.
        // The forced barrier closes a race between exception generation and
        // delivery that only a real kernel has. `kernel` is set by win32() and
        // propagated by adapters that wrap it; model tables leave it false and
        // keep their exact event sequence. It also requires an actual armed DR0.
        // The forced barrier measured WORSE than polling (3/40 vs 1/40 detach in a
        // 40-run A/B), so it is off by default. Kept behind an explicit opt-in for
        // future A/B work only; not a supported configuration.
        const bool barrierEnabled = GetEnvironmentVariableW(L"HX_DETACH_BARRIER", nullptr, 0) != 0;
        if (!ops.break_process || !everArmed || !ops.kernel || !barrierEnabled) {
            for (size_t cycle = 1; cycle <= kMaxQuiesceCycles; ++cycle) {
                size_t owned = 0;
                if (!drain_queued(owned)) return false;
                if (owned == 0) return true;
                diag_dump("quiesce-cycle-owned");
            }
            note_error("Owned watch exceptions did not quiesce within the cycle cap", ERROR_INVALID_STATE);
            diag_dump("quiesce-cap");
            return false;
        }

        for (size_t cycle = 1; cycle <= kMaxQuiesceCycles; ++cycle) {
            // 0. Clear any event still outstanding from the drain so
            //    DebugBreakProcess can create its barrier thread.
            if (eventOutstanding) {
                size_t ignored = 0;
                if (!drain_queued(ignored)) return false;
            }
            // 1. Force one genuine break barrier and consume it. The barrier's
            //    delivery is ordered after every previously generated event.
            if (!ops.break_process(context(), binding.process)) {
                note_error("DebugBreakProcess failed during pre-detach flush", last_error());
                return false;
            }
            breakPending = true;
            if (!pump_bootstrap(true)) return false;
            // 2. Drain everything the barrier proved must already be posted.
            size_t owned = 0;
            // pump_bootstrap leaves the barrier event outstanding; drain_queued
            // consumes it first (it is a breakpoint, not ours) and then the rest.
            if (!eventOutstanding) {
                note_error("Pre-detach barrier was not held after acquisition", ERROR_INVALID_STATE);
                return false;
            }
            if (!drain_queued(owned)) return false;
            if (owned == 0) {
                diag_dump("flush-barrier-clean");
                return true;
            }
            diag_dump("flush-barrier-owned");
        }
        note_error("Owned watch exceptions did not quiesce within the cycle cap", ERROR_INVALID_STATE);
        diag_dump("quiesce-cap");
        return false;
    }

    bool release() {
        struct Scope {
            bool& releasing;
            ~Scope() { releasing = false; }
        } scope{releasing};
        releasing = true;
        opaqueCloseAttempted = false;
        exitConfirmationPending = false;
        ++releaseSequence;
        phase = DebugPhase::RecoveryPending;
        publish();
        Life life = process_life();
        const bool processQueryFailed = life == Life::Unknown;
        if (killPending && attached && life != Life::Exited) {
            if (ops.kill_on_exit(context(), FALSE)) killPending = false;
            else note_error("DebugSetProcessKillOnExit(FALSE) retry failed", last_error());
        }
        bool barrierAcquired = eventOutstanding || processExited;
        if (attached && life == Life::Running && !processExitObserved) barrierAcquired = ensure_release_barrier();
        if (eventOutstanding && !eventPrepared && !processExited && event.dwProcessId == binding.pid) {
            bool matched = false;
            prepare_event(true, matched);
        }
        if (barrierAcquired && watchDrainPending && !byteRecoveryPending && !processExited && !processExitObserved &&
            eventPrepared) {
            churnFailure = false;
            if (!capture_threads(true)) {
                if (churnFailure) {
                    // A churning armed thread set is retried inside the drain,
                    // which re-barriers; keep the barrier so it gets that chance.
                    failureCode = ERROR_SUCCESS;
                    failureText.clear();
                } else {
                    barrierAcquired = false;
                }
            }
        }
        recover_bytes();
        publish();
        restore_registers();
        if (!byteRecoveryPending) {
            for (auto& thread : threads)
                if (!thread.restorePending && !terminal_thread(thread) && !thread.terminalContinued) resume(thread);
        }
        close_files();
        close_threads();
        if (barrierAcquired && !has_pending_restore_writes() && !byteRecoveryPending && watchDrainPending && !processExitObserved && !processQueryFailed) {
            if (drain_watch_events()) barrierAcquired = true;
            // A failed drain may have suspended threads for a stop we no longer
            // hold. Release every owned increment whose register debt is already
            // discharged so Retry can continue without leaking suspensions.
            for (auto& thread : threads)
                if (!thread.restorePending && !terminal_thread(thread) && !thread.terminalContinued) resume(thread);
        }
        bool awaitExitOnly = false;
        if (!byteRecoveryPending && (!watchDrainPending || processExitObserved || processExited) &&
            (!has_restores() || terminal_can_continue())) {
            // Safe release-only counts/handles do not block event continuation or
            // detach. Their exact records, worker and process lease remain owned.
            bool eventReady = eventPrepared || processExited || (eventOutstanding && event.dwProcessId != binding.pid);
            if (eventOutstanding && eventReady) continue_event();
            reap_terminal_threads();
            if (processExitObserved && !eventOutstanding) {
                life = process_life();
                if (life == Life::Exited) attached = false;
                else if (life == Life::Running && failureCode == ERROR_SUCCESS) {
                    awaitExitOnly = true;
                    note_error("Terminal continuation awaits the exact held-process signal", ERROR_BUSY);
                }
            }
            if (attached && !eventOutstanding && !processExited && !processExitObserved &&
                (bootstrapPending || breakPending)) {
                if (pump_bootstrap(true)) {
                    barrierAcquired = true;
                    close_files();
                    continue_event();
                }
            }
            if (attached && !eventOutstanding && !has_restores() && !bootstrapPending && !breakPending &&
                (barrierAcquired || processExitObserved) && !processQueryFailed) {
                life = process_life();
                if (life == Life::Exited) attached = false;
                else if (life == Life::Running && !processExitObserved) {
                    armedAtDetach = armedTids.size();
                    for (const auto& thread : threads)
                        if (thread.ownsDr0) ++armedAtDetach;
                    diag_dump("detach-decision");
                    std::string why;
                    // Measurement-only switch to A/B the pre-detach flush. Off by
                    // default; not a supported configuration.
                    const bool flushEnabled =
                        GetEnvironmentVariableW(L"HX_NO_DETACH_FLUSH", nullptr, 0) == 0;
                    if (flushEnabled && !flush_before_detach()) {
                        // A queued owned #DB must never survive detach. Retain the
                        // reservation and let an explicit retry drain again.
                        note_error("Refusing detach: debug event queue not drained", ERROR_BUSY);
                    } else if (!prove_release_before_detach(why)) {
                        // Impossible-by-construction: never detach while any live
                        // thread could still own our DR0.
                        note_error("Refusing detach: " + why, ERROR_INVALID_STATE);
                    } else if (ops.detach(context(), binding.pid)) {
                        attached = false;
                        killPending = false;
                    } else note_error("DebugActiveProcessStop failed", last_error());
                } else if (life == Life::Running) {
                    // Preserve an earlier exit-confirmation request: the exact
                    // held-process signal may simply lag the continued terminal
                    // event. Only a fresh error may require explicit retry.
                    if (!awaitExitOnly) awaitExitOnly = failureCode == ERROR_SUCCESS;
                    note_error("Process-exit event was continued but exact process exit is not yet confirmed", ERROR_BUSY);
                }
            }
            if (processExited && !eventOutstanding) {
                attached = false;
                bootstrapPending = false;
                breakPending = false;
            }
        }
        close_threads();
        bool handleDebt = std::any_of(files.begin(), files.end(), [](const File& file) { return valid_handle(file.handle); }) ||
                          opaque_debt() != 0;
        for (const auto& thread : threads)
            handleDebt = handleDebt || valid_handle(thread.handle) || thread.suspensionOwned ||
                         thread.restorePending || thread.ownsDr0;
        if (!attached && !eventOutstanding && !byteRecoveryPending && !handleDebt) {
            finish();
            return true;
        }
        exitConfirmationPending = awaitExitOnly && !eventOutstanding &&
                                  failureCode == ERROR_BUSY && attached;
        if (failureCode == ERROR_SUCCESS) note_error("Debugger release obligations remain pending", ERROR_BUSY);
        publish();
        return false;
    }

    void confirm_exit() {
        clear_error();
        Life life = process_life();
        if (life == Life::Exited) {
            exitConfirmationPending = false;
            release();
        } else if (life == Life::Unknown) {
            exitConfirmationPending = false;
            phase = DebugPhase::RecoveryPending;
            publish();
        } else {
            note_error("Awaiting exact held-process exit after successful terminal continuation", ERROR_BUSY);
            publish();
        }
    }

    void unregister() {
        if (!registered) return;
        auto& values = registry();
        std::lock_guard lock(values.mutex);
        auto* link = &values.head;
        while (*link && link->get() != this) link = &(*link)->registryNext;
        if (*link) {
            *link = registryNext;
            registryNext.reset();
            ++values.generation;
        }
        registered = false;
    }

    void finish() {
        if (registered) {
            auto& values = registry();
            std::lock_guard registryLock(values.mutex);
            std::lock_guard stateLock(mutex);
            finalizing = true;
            ++values.generation;
        } else {
            std::lock_guard lock(mutex);
            finalizing = true;
        }
        phase = DebugPhase::RecoveryPending;
        publish();
        std::shared_ptr<void> owner;
        std::shared_ptr<void> processContext;
        DebugStoppedWork cancelledWork;
        DebugStoppedWork cancelledRecovery;
        uint64_t cancelledSequence = 0;
        bool cancelledResult = false;
        {
            std::lock_guard lock(mutex);
            owner = std::move(binding.sessionOwner);
            processContext = std::move(binding.processContext);
            if (command != Command::None) {
                cancelledSequence = commandSequence;
                cancelledResult = command == Command::Stop || command == Command::Retry;
                command = Command::None;
                cancelledWork = std::move(commandWork);
                cancelledRecovery = std::move(commandRecovery);
            }
        }
        cancelledWork = {};
        cancelledRecovery = {};
        recovery = {};
        processContext.reset();
        owner.reset();
        // Keep the ID findable until every capture has dropped, but do not query
        // a finalizing binding whose process/context are being released.
        phase = DebugPhase::Released;
        publish();
        unregister();
        {
            std::lock_guard lock(mutex);
            finalizing = false;
            if (cancelledSequence) {
                commandResult = cancelledResult;
                acknowledgedSequence = cancelledSequence;
                assign_error(&replyError, cancelledResult ? "" : "Reservation released before the queued work could start");
            }
            cv.notify_all();
        }
    }

    bool retire_exited_threads() {
        bool complete = true;
        for (auto& thread : threads) {
            if (!valid_handle(thread.handle)) continue;
            if (!thread.exited) {
                DWORD waited = ops.wait_thread(context(), thread.handle);
                if (waited == WAIT_OBJECT_0) {
                    discharge_exit(thread);
                } else if (waited != WAIT_TIMEOUT) {
                    note_error("Held-thread exit query failed during watch cleanup",
                               waited == WAIT_FAILED ? last_error() : ERROR_INVALID_DATA);
                    complete = false;
                }
            }
            if (thread.exited) {
                if (ops.close_handle(context(), thread.handle)) thread.handle = nullptr;
                else {
                    note_error("Closing an exited owned watch thread failed", last_error());
                    complete = false;
                }
            }
        }
        threads.erase(std::remove_if(threads.begin(), threads.end(), [](const Thread& thread) {
            return thread.exited && !valid_handle(thread.handle) && !thread.suspensionOwned &&
                !thread.restorePending && !thread.ownsDr0;
        }), threads.end());
        return complete;
    }

    bool start_watch(DebugWatchSpec spec) {
        if (phase != DebugPhase::Starting) {
            note_error("This reservation has already been used", ERROR_BUSY);
            publish();
            return false;
        }
        if (!valid_watch(spec)) {
            finish();
            return false;
        }
        watch = spec;
        if (!acquire_initial(true)) return false; // Watch arms/restores DR0, so it needs the pre-attach baseline.
        for (size_t index : capturedIndices) {
            const auto& thread = threads[index];
            const CONTEXT& base = thread.baselineValid ? thread.baseline : thread.captured;
            if ((base.Dr7 & 3) != 0)
                return fail("DR0 is already enabled; refusing to overwrite another watch", ERROR_BUSY);
        }
        for (size_t index : capturedIndices)
            if (!arm(threads[index])) return fail("Arming initial watch failed", failureCode);
        bool resumed = true;
        for (size_t index : capturedIndices) resumed = resume(threads[index]) && resumed;
        if (!resumed || !close_files() || !continue_event()) {
            if (failureText.empty())
                note_error("Watch acquisition could not return the stopped threads to the target", ERROR_INVALID_STATE);
            phase = DebugPhase::RecoveryPending;
            publish();
            return false;
        }
        phase = DebugPhase::Watching;
        capturedIndices.clear();
        views.clear();
        publish();
        return true;
    }

    bool run_work(DebugStoppedWork work, DebugStoppedWork registeredRecovery) {
        if (phase != DebugPhase::Starting || !work || !registeredRecovery) {
            note_error("Stopped work requires an unused reservation and pre-registered work/recovery", ERROR_INVALID_PARAMETER);
            if (phase == DebugPhase::Starting) finish();
            else publish();
            return false;
        }
        recovery = std::move(registeredRecovery);
        if (!acquire_initial()) return false;
        byteRecoveryPending = true; // Even a throwing callback may have changed bytes.
        publish();
        callbackError.clear();
        DebugWorkResult result = DebugWorkResult::RecoveryPending;
        try {
            result = work(views, callbackError);
        } catch (const std::bad_alloc&) {
            return fail("Stopped work threw an allocation exception; the barrier remains held", ERROR_NOT_ENOUGH_MEMORY);
        } catch (...) {
            return fail("Stopped work threw; the barrier remains held", ERROR_UNHANDLED_EXCEPTION);
        }
        if (result == DebugWorkResult::RecoveryPending) {
            note_error(callbackError.empty() ? "Stopped work requires verified byte recovery" : callbackError,
                       ERROR_INVALID_DATA);
            phase = DebugPhase::RecoveryPending;
            publish();
            return false;
        }
        byteRecoveryPending = false;
        work = {}; // Publication captures must not outlive release completion.
        bool released = release();
        if (result == DebugWorkResult::Refused && released) {
            note_error(callbackError.empty() ? "Stopped work refused publication" : callbackError, ERROR_ACCESS_DENIED);
            publish();
        }
        return result == DebugWorkResult::Complete && released;
    }

    void watch_one_event() {
        clear_error();
        Life life = process_life();
        if (life == Life::Exited) { release(); return; }
        if (life == Life::Unknown) { phase = DebugPhase::RecoveryPending; publish(); return; }
        bool timedOut = false;
        if (!wait_event(kPollMilliseconds, timedOut)) {
            if (!timedOut) { phase = DebugPhase::RecoveryPending; publish(); }
            return;
        }
        bool matched = false;
        if (!prepare_event(false, matched)) { phase = DebugPhase::RecoveryPending; publish(); return; }
        if (processExitObserved) { release(); return; }
        if (!close_files() || !continue_event()) { phase = DebugPhase::RecoveryPending; publish(); return; }
        if (!retire_exited_threads()) { phase = DebugPhase::RecoveryPending; publish(); return; }
        files.erase(std::remove_if(files.begin(), files.end(), [](const File& file) {
            return !valid_handle(file.handle);
        }), files.end());
        publish();
    }

    bool submit(Command requested, DebugWatchSpec spec, DebugStoppedWork work,
                DebugStoppedWork registeredRecovery, std::string* error) {
        {
            std::unique_lock lock(mutex);
            if (finalizing) {
                bool idempotent = requested == Command::Stop || requested == Command::Retry;
                if (idempotent && workerID != std::this_thread::get_id())
                    cv.wait(lock, [&] { return !finalizing; });
                assign_error(error, idempotent ? "" : "Debugger reservation is finalizing release");
                return idempotent;
            }
            if (published.phase == DebugPhase::Released) {
                bool idempotent = requested == Command::Stop || requested == Command::Retry;
                assign_error(error, idempotent ? "" : "Debugger reservation is released");
                return idempotent;
            }
            if (workerID == std::this_thread::get_id()) {
                assign_error(error, "A debugger callback cannot synchronously command its own worker");
                return false;
            }
        }
        std::unique_lock serial(submitMutex);
        std::unique_lock lock(mutex);
        if (finalizing) {
            bool idempotent = requested == Command::Stop || requested == Command::Retry;
            if (idempotent) cv.wait(lock, [&] { return !finalizing; });
            assign_error(error, idempotent ? "" : "Debugger reservation is finalizing release");
            return idempotent;
        }
        if (!published.workerAlive || published.phase == DebugPhase::Released) {
            bool idempotent = requested == Command::Stop || requested == Command::Retry;
            assign_error(error, idempotent ? "" : "Debugger reservation is released");
            return idempotent;
        }
        commandWatch = spec;
        commandWork = std::move(work);
        commandRecovery = std::move(registeredRecovery);
        command = requested;
        uint64_t sequence = ++commandSequence;
        cv.notify_all();
        cv.wait(lock, [&] { return acknowledgedSequence >= sequence || !published.workerAlive; });
        bool acknowledged = acknowledgedSequence >= sequence;
        bool result = acknowledged ? commandResult :
            (published.phase == DebugPhase::Released && (requested == Command::Stop || requested == Command::Retry));
        if (result && !acknowledged) assign_error(error, "");
        else assign_error(error, replyError);
        return result;
    }

    void orphan() noexcept {
        try {
            std::lock_guard lock(mutex);
            if (published.phase == DebugPhase::Released) return;
            published.orphaned = true;
            orphanStopRequested = true;
            cv.notify_all();
        } catch (...) {
            // The registry and detached worker already strongly own this Impl.
        }
    }

    void worker() noexcept {
        {
            std::unique_lock lock(mutex);
            workerID = std::this_thread::get_id();
            published.workerThreadID = GetCurrentThreadId();
            workerStarted = true;
            cv.notify_all();
            cv.wait(lock, [&] { return activated || cancelled; });
            if (cancelled) {
                published.phase = DebugPhase::Released;
                published.workerAlive = false;
                cv.notify_all();
                return;
            }
        }
        for (;;) {
            Command requested = Command::None;
            DebugWatchSpec spec{};
            DebugStoppedWork work;
            DebugStoppedWork registeredRecovery;
            uint64_t sequence = 0;
            {
                std::unique_lock lock(mutex);
                if (command == Command::None && !orphanStopRequested && phase != DebugPhase::Watching &&
                    phase != DebugPhase::Released) {
                    if (exitConfirmationPending)
                        cv.wait_for(lock, std::chrono::milliseconds(kPollMilliseconds), [&] {
                            return command != Command::None || orphanStopRequested;
                        });
                    else cv.wait(lock, [&] { return command != Command::None || orphanStopRequested; });
                }
                requested = command;
                if (requested != Command::None) {
                    command = Command::None;
                    spec = commandWatch;
                    work = std::move(commandWork);
                    registeredRecovery = std::move(commandRecovery);
                    sequence = commandSequence;
                } else if (orphanStopRequested) {
                    requested = Command::Stop;
                    orphanStopRequested = false;
                }
            }
            bool result = false;
            try {
                if (requested != Command::None) {
                    clear_error();
                    switch (requested) {
                    case Command::Watch: result = start_watch(spec); break;
                    case Command::Work: result = run_work(std::move(work), std::move(registeredRecovery)); break;
                    case Command::Stop:
                    case Command::Retry: result = phase == DebugPhase::Released || release(); break;
                    default: break;
                    }
                } else if (phase == DebugPhase::Watching) watch_one_event();
                else if (exitConfirmationPending) confirm_exit();
            } catch (const std::bad_alloc&) {
                note_error("Debugger operation threw an allocation exception", ERROR_NOT_ENOUGH_MEMORY);
                phase = DebugPhase::RecoveryPending;
                publish();
            } catch (...) {
                note_error("Debugger operation threw; exact obligations remain owned", ERROR_UNHANDLED_EXCEPTION);
                phase = DebugPhase::RecoveryPending;
                publish();
            }
            {
                std::lock_guard lock(mutex);
                if (sequence) {
                    commandResult = result;
                    assign_error(&replyError, failureText);
                    acknowledgedSequence = sequence;
                }
                if (phase == DebugPhase::Released) published.workerAlive = false;
                cv.notify_all();
            }
            if (phase == DebugPhase::Released) return;
        }
    }

    static bool register_reservation(const std::shared_ptr<Impl>& value, std::string& error) {
        auto& values = registry();
        for (;;) {
            std::vector<std::shared_ptr<Impl>> candidates;
            std::vector<std::shared_ptr<Activity>> activities;
            uint64_t generation = 0;
            {
                std::lock_guard lock(values.mutex);
                generation = values.generation;
                for (auto item = values.head; item; item = item->registryNext)
                    if (item->binding.realm == value->binding.realm && item->published.pid == value->binding.pid &&
                        !item->reservationExited)
                        candidates.push_back(item);
                for (auto item = values.activities; item; item = item->registryNext)
                    if (item->realm == value->binding.realm && item->pid == value->binding.pid && !item->reservationExited)
                        activities.push_back(item);
            }
            bool busy = false;
            std::vector<std::shared_ptr<Impl>> exited;
            std::vector<std::shared_ptr<Activity>> exitedActivities;
            exited.reserve(candidates.size());
            exitedActivities.reserve(activities.size());
            for (auto& candidate : candidates) {
                DebugProcessBinding lease;
                {
                    std::lock_guard lock(candidate->mutex);
                    if (candidate->published.phase == DebugPhase::Released || candidate->published.processExited) continue;
                    if (candidate->finalizing) { busy = true; continue; }
                    lease = candidate->binding;
                }
                // Never query a process or wait for a worker under the registry.
                DWORD wait = lease.wait_process(lease.processContext.get(), lease.process);
                if (wait != WAIT_OBJECT_0) busy = true; // Unknown is deliberately busy.
                else exited.push_back(candidate);
            }
            for (auto& activity : activities) {
                if (activity->query_life() == Life::Exited) exitedActivities.push_back(activity);
                else busy = true;
            }
            std::lock_guard lock(values.mutex);
            if (generation != values.generation) continue;
            for (auto& candidate : exited) candidate->reservationExited = true;
            for (auto& activity : exitedActivities) activity->reservationExited = true;
            if (busy) {
                assign_error(&error, "This process already has an exclusive debugger reservation or recovery debt");
                return false;
            }
            if (values.lastID == kActivityTag - 1) {
                assign_error(&error, "Debugger recovery ID space is exhausted");
                return false;
            }
            value->published.recoveryID = ++values.lastID;
            value->registryNext = values.head;
            values.head = value;
            value->registered = true;
            ++values.generation;
            return true;
        }
    }
};

DebugController::Impl::Life DebugController::Impl::Activity::query_life() {
    {
        std::lock_guard lock(mutex);
        if (!published.pending() || published.processExited) return Life::Exited;
        if (starting || finalizing) return Life::Unknown;
    }
    std::unique_lock operation(operationMutex, std::try_to_lock);
    if (!operation.owns_lock()) return Life::Unknown;
    {
        std::lock_guard lock(mutex);
        if (!published.pending() || published.processExited) return Life::Exited;
        if (starting || finalizing) return Life::Unknown;
    }
    DWORD wait = binding.wait_process(binding.owner.get());
    if (wait == WAIT_OBJECT_0) {
        std::lock_guard lock(mutex);
        published.processExited = true;
        return Life::Exited;
    }
    return wait == WAIT_TIMEOUT ? Life::Running : Life::Unknown;
}

void DebugController::Impl::Activity::unregister() {
    if (!registered) return;
    auto& values = Impl::registry();
    std::lock_guard lock(values.mutex);
    auto* link = &values.activities;
    while (*link && link->get() != this) link = &(*link)->registryNext;
    if (*link) {
        *link = registryNext;
        registryNext.reset();
        ++values.generation;
    }
    registered = false;
}

bool DebugController::Impl::Activity::retry(bool complete, std::string* error) {
    {
        std::unique_lock lock(mutex);
        if (!published.pending()) { assign_error(error, ""); return true; }
        if (starting && !complete) {
            assign_error(error, "The initial process activity producer is still running");
            return false;
        }
        if (finalizing) {
            if (finalizingThread != GetCurrentThreadId()) cv.wait(lock, [&] { return !finalizing; });
            assign_error(error, "");
            return true;
        }
        if (operationThread == GetCurrentThreadId()) {
            assign_error(error, "A process activity cleanup callback cannot reenter its own release");
            return false;
        }
    }
    std::unique_lock operation(operationMutex);
    {
        std::unique_lock lock(mutex);
        if (!published.pending()) { assign_error(error, ""); return true; }
        if (finalizing) {
            operation.unlock();
            if (finalizingThread != GetCurrentThreadId()) cv.wait(lock, [&] { return !finalizing; });
            assign_error(error, "");
            return true;
        }
        if (starting && !complete) {
            assign_error(error, "The initial process activity producer is still running");
            return false;
        }
        starting = false;
        published.phase = DebugPhase::RecoveryPending;
        operationThread = GetCurrentThreadId();
    }
    struct OperationScope {
        Activity& activity;
        ~OperationScope() {
            std::lock_guard lock(activity.mutex);
            activity.operationThread = 0;
        }
    } operationScope{*this};
    DWORD code = ERROR_SUCCESS;
    bool exited = false;
    {
        std::lock_guard lock(mutex);
        exited = published.processExited;
    }
    if (!exited) {
        DWORD wait = binding.wait_process(binding.owner.get());
        if (wait == WAIT_OBJECT_0) exited = true;
        else if (wait != WAIT_TIMEOUT)
            code = wait == WAIT_FAILED && binding.last_error ? binding.last_error(binding.owner.get()) : ERROR_INVALID_DATA;
    }
    callbackError.clear();
    bool released = false;
    try {
        released = binding.release(binding.owner.get(), callbackError);
        if (!released && code == ERROR_SUCCESS && binding.last_error) code = binding.last_error(binding.owner.get());
    } catch (const std::bad_alloc&) {
        code = ERROR_NOT_ENOUGH_MEMORY;
        assign_error(&callbackError, "Process activity release threw an allocation exception");
    } catch (...) {
        code = ERROR_UNHANDLED_EXCEPTION;
        assign_error(&callbackError, "Process activity release threw; its exact owner remains retained");
    }
    size_t handles = binding.owned_handles ? binding.owned_handles(binding.owner.get()) : 0;
    size_t allocations = binding.remote_allocations ? binding.remote_allocations(binding.owner.get()) : 0;
    released = released && handles == 0 && allocations == 0;
    {
        std::lock_guard lock(mutex);
        published.processExited = exited;
        published.countsKnown = true;
        published.ownedHandles = handles;
        published.remoteAllocations = allocations;
        published.errorCode = released ? ERROR_SUCCESS : (code == ERROR_SUCCESS ? ERROR_BUSY : code);
        if (released) published.error.clear();
        else if (!callbackError.empty()) assign_error(&published.error, callbackError);
        else assign_error(&published.error, "Process activity cleanup remains pending; original work is never replayed");
        assign_error(error, published.error);
        if (!released) return false;
        finalizing = true;
        finalizingThread = GetCurrentThreadId();
    }
    std::shared_ptr<void> owner = std::move(binding.owner);
    operation.unlock();
    owner.reset();
    {
        std::lock_guard lock(mutex);
        published.phase = DebugPhase::Released;
    }
    unregister();
    {
        std::lock_guard lock(mutex);
        finalizing = false;
        cv.notify_all();
    }
    return true;
}

std::shared_ptr<DebugController> DebugController::reserve(DebugProcessBinding binding, std::string& error) {
    error.clear();
    if (binding.sessionOwner.use_count() == 0 || !binding.ops || !complete_ops(*binding.ops) || !valid_handle(binding.process) ||
        !binding.pid || !binding.sessionID || !binding.wait_process || !binding.process_error ||
        !binding.bootstrapStart || !binding.bootstrapTrap) {
        assign_error(&error, "Debugger reservation requires a complete operation table and exact leased process/bootstrap identity");
        return {};
    }
    std::shared_ptr<Impl> impl;
    try {
        impl = std::make_shared<Impl>(std::move(binding));
        auto wrapper = std::shared_ptr<DebugController>(new DebugController(impl));
        std::thread thread([owner = impl] { owner->worker(); });
        try { thread.detach(); }
        catch (...) {
            {
                std::lock_guard lock(impl->mutex);
                impl->cancelled = true;
                impl->cv.notify_all();
            }
            thread.join(); // No acquisition and no registry/UI/Target lock is held.
            throw;
        }
        if (!Impl::register_reservation(impl, error)) {
            std::lock_guard lock(impl->mutex);
            impl->cancelled = true;
            impl->cv.notify_all();
            return {};
        }
        {
            std::lock_guard lock(impl->mutex);
            impl->activated = true;
            impl->cv.notify_all();
        }
        return wrapper;
    } catch (...) {
        if (impl) {
            impl->unregister();
            std::lock_guard lock(impl->mutex);
            impl->cancelled = true;
            impl->cv.notify_all();
        }
        assign_error(&error, "Unable to allocate the debugger reservation and durable worker before attach");
        return {};
    }
}

DebugController::~DebugController() { orphan(); }

bool DebugController::start_watch(DebugWatchSpec spec, std::string& error) {
    return impl_->submit(Impl::Command::Watch, spec, {}, {}, &error);
}

bool DebugController::run_stopped(DebugStoppedWork work, DebugStoppedWork recovery, std::string& error) {
    return impl_->submit(Impl::Command::Work, {}, std::move(work), std::move(recovery), &error);
}

bool DebugController::stop(std::string* error) {
    return impl_->submit(Impl::Command::Stop, {}, {}, {}, error);
}

bool DebugController::retry(std::string* error) {
    return impl_->submit(Impl::Command::Retry, {}, {}, {}, error);
}

DebugControllerStatus DebugController::status() const { return impl_->get_status(); }

std::vector<DebugHit> DebugController::hits() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->hitList;
}

void DebugController::orphan() noexcept { if (impl_) impl_->orphan(); }

DebugMutationLock::DebugMutationLock(DWORD pid, const void* realm)
    : lock_(DebugController::Impl::registry().mutex), allowed_(pid != 0), pid_(pid), realm_(realm) {
    auto& values = DebugController::Impl::registry();
    DWORD caller = GetCurrentThreadId();
    for (auto item = values.head; item; item = item->registryNext) {
        if (item->binding.pid != pid || item->binding.realm != realm || item->reservationExited) continue;
        std::lock_guard state(item->mutex);
        const auto& status = item->published;
        if (!status.pending() || status.processExited) continue;
        if (status.workerThreadID == caller && status.attached && status.eventOutstanding &&
            (status.phase == DebugPhase::Stopped || status.phase == DebugPhase::RecoveryPending)) continue;
        allowed_ = false;
        break;
    }
    if (allowed_) for (auto item = values.activities; item; item = item->registryNext) {
        if (item->pid != pid || item->realm != realm || item->reservationExited) continue;
        std::lock_guard state(item->mutex);
        if (item->published.pending() && !item->published.processExited) {
            allowed_ = false;
            break;
        }
    }
}

uint64_t DebugMutationLock::retain_activity(ProcessActivityBinding binding, std::string& error) {
    error.clear();
    uint64_t id = 0;
    try {
        if (!lock_.owns_lock() || !allowed_ || !pid_ || binding.owner.use_count() == 0 ||
            !binding.wait_process || !binding.release) {
            assign_error(&error, "Process activity requires an admitted PID/realm and pre-registered strong owner/cleanup");
        } else {
            auto& values = DebugController::Impl::registry();
            bool busy = false;
            // An owning stopped worker can enter ordinary mutation, but cannot
            // start raw remote execution while its debugger barrier is attached.
            for (auto item = values.head; item; item = item->registryNext) {
                if (item->binding.pid != pid_ || item->binding.realm != realm_ || item->reservationExited) continue;
                std::lock_guard state(item->mutex);
                if (item->published.pending() && !item->published.processExited) busy = true;
            }
            for (auto item = values.activities; item; item = item->registryNext) {
                if (item->pid != pid_ || item->realm != realm_ || item->reservationExited) continue;
                std::lock_guard state(item->mutex);
                if (item->published.pending() && !item->published.processExited) busy = true;
            }
            if (busy) assign_error(&error, "Raw process activity cannot overlap a live/unknown debugger or activity owner");
            else if (values.lastActivityID == kActivityTag - 1)
                assign_error(&error, "Process activity recovery ID space is exhausted");
            else {
                auto activity = std::make_shared<DebugController::Impl::Activity>(binding, pid_, realm_);
                id = kActivityTag | ++values.lastActivityID;
                activity->published.recoveryID = id;
                activity->registryNext = values.activities;
                activity->registered = true;
                values.activities = activity;
                ++values.generation;
            }
        }
    } catch (...) {
        assign_error(&error, "Unable to allocate durable process activity ownership before native acquisition");
    }
    allowed_ = false;
    if (lock_.owns_lock()) lock_.unlock();
    return id;
}

bool debugger_process_reserved(DWORD pid, const void* realm) {
    auto& values = DebugController::Impl::registry();
    for (;;) {
        uint64_t generation = 0;
        std::vector<std::shared_ptr<DebugController::Impl>> candidates;
        std::vector<std::shared_ptr<DebugController::Impl::Activity>> activities;
        {
            std::lock_guard lock(values.mutex);
            generation = values.generation;
            for (auto item = values.head; item; item = item->registryNext)
                if (item->binding.pid == pid && item->binding.realm == realm && !item->reservationExited)
                    candidates.push_back(item);
            for (auto item = values.activities; item; item = item->registryNext)
                if (item->pid == pid && item->realm == realm && !item->reservationExited) activities.push_back(item);
        }
        bool busy = false;
        std::vector<std::shared_ptr<DebugController::Impl>> exited;
        std::vector<std::shared_ptr<DebugController::Impl::Activity>> exitedActivities;
        exited.reserve(candidates.size());
        exitedActivities.reserve(activities.size());
        for (auto& item : candidates) {
            DebugProcessBinding lease;
            {
                std::lock_guard lock(item->mutex);
                if (!item->published.pending() || item->published.processExited) continue;
                if (item->finalizing) { busy = true; continue; }
                lease = item->binding;
            }
            if (lease.wait_process(lease.processContext.get(), lease.process) == WAIT_OBJECT_0) exited.push_back(item);
            else busy = true;
        }
        for (auto& activity : activities) {
            if (activity->query_life() == DebugController::Impl::Life::Exited) exitedActivities.push_back(activity);
            else busy = true;
        }
        std::lock_guard lock(values.mutex);
        if (generation != values.generation) continue;
        for (auto& item : exited) item->reservationExited = true;
        for (auto& item : exitedActivities) item->reservationExited = true;
        return busy;
    }
}

bool complete_process_activity(uint64_t recoveryID, std::string* error) {
    std::shared_ptr<DebugController::Impl::Activity> target;
    auto& values = DebugController::Impl::registry();
    {
        std::lock_guard lock(values.mutex);
        for (auto item = values.activities; item; item = item->registryNext)
            if (item->published.recoveryID == recoveryID) { target = item; break; }
        if (!target) {
            uint64_t serial = recoveryID & ~kActivityTag;
            bool retired = (recoveryID & kActivityTag) && serial != 0 && serial <= values.lastActivityID;
            assign_error(error, retired ? "" : "Unknown process activity recovery ID");
            return retired;
        }
    }
    return target->retry(true, error);
}

bool retry_process_activity(uint64_t recoveryID, std::string* error) {
    std::shared_ptr<DebugController::Impl::Activity> target;
    auto& values = DebugController::Impl::registry();
    {
        std::lock_guard lock(values.mutex);
        for (auto item = values.activities; item; item = item->registryNext)
            if (item->published.recoveryID == recoveryID) { target = item; break; }
        if (!target) {
            uint64_t serial = recoveryID & ~kActivityTag;
            bool retired = (recoveryID & kActivityTag) && serial != 0 && serial <= values.lastActivityID;
            assign_error(error, retired ? "" : "Unknown process activity recovery ID");
            return retired;
        }
    }
    return target->retry(false, error);
}

std::vector<ProcessActivityStatus> process_activity_recoveries() {
    std::vector<std::shared_ptr<DebugController::Impl::Activity>> candidates;
    auto& values = DebugController::Impl::registry();
    {
        std::lock_guard lock(values.mutex);
        for (auto item = values.activities; item; item = item->registryNext) candidates.push_back(item);
    }
    std::vector<ProcessActivityStatus> result;
    result.reserve(candidates.size());
    for (auto& activity : candidates) {
        auto status = activity->status();
        if (status.pending()) result.push_back(std::move(status));
    }
    return result;
}

std::vector<DebugControllerStatus> orphaned_debugger_recoveries() {
    std::vector<std::shared_ptr<DebugController::Impl>> candidates;
    auto& values = DebugController::Impl::registry();
    {
        std::lock_guard lock(values.mutex);
        for (auto item = values.head; item; item = item->registryNext) candidates.push_back(item);
    }
    std::vector<DebugControllerStatus> result;
    result.reserve(candidates.size());
    for (auto& item : candidates) {
        auto status = item->get_status();
        if (status.orphaned && status.pending()) result.push_back(std::move(status));
    }
    return result;
}

bool retry_orphaned_debugger_recovery(uint64_t recoveryID, std::string* error) {
    std::shared_ptr<DebugController::Impl> target;
    auto& values = DebugController::Impl::registry();
    {
        std::lock_guard lock(values.mutex);
        for (auto item = values.head; item; item = item->registryNext) {
            if (item->published.recoveryID == recoveryID) { target = item; break; }
        }
        if (!target) {
            bool retired = recoveryID != 0 && recoveryID <= values.lastID;
            assign_error(error, retired ? "" : "Unknown debugger recovery ID");
            return retired;
        }
    }
    return target->submit(DebugController::Impl::Command::Retry, {}, {}, {}, error);
}

} // namespace hx
