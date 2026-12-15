#pragma once

#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace hx {

// A read-only debug-register snapshot taken before any debugger attach. Windows
// can normalize inactive DR0-DR3 addresses at DebugActiveProcess, so a post-attach
// capture is not the thread's original state. The baseline is the only honest
// source for what must be restored when the watch is released.
struct DebugRegisterBaseline {
    DWORD tid = 0;
    CONTEXT context{};
};

// An immutable, per-owner operation table. All native debugger calls run on the
// controller's worker; injected callbacks must preserve the same semantics.
struct DebugOps {
    std::shared_ptr<void> context;
    bool native = false;
    // True only when these ops ultimately drive the real Windows debug API.
    // Adapters that wrap win32() (e.g. the native fixture bridge) keep native
    // false for their opaque context but propagate this, so kernel-ordering
    // workarounds run against the real kernel and not against a model table.
    bool kernel = false;
    BOOL (*attach)(void*, DWORD) noexcept = nullptr;
    BOOL (*detach)(void*, DWORD) noexcept = nullptr;
    BOOL (*kill_on_exit)(void*, BOOL) noexcept = nullptr;
    BOOL (*break_process)(void*, HANDLE) noexcept = nullptr;
    BOOL (*wait_event)(void*, DEBUG_EVENT*, DWORD) noexcept = nullptr;
    BOOL (*continue_event)(void*, DWORD, DWORD, DWORD) noexcept = nullptr;
    bool (*snapshot_threads)(void*, DWORD, std::vector<DWORD>&) = nullptr;
    HANDLE (*open_thread)(void*, DWORD) noexcept = nullptr;
    DWORD (*thread_pid)(void*, HANDLE) noexcept = nullptr;
    DWORD (*thread_id)(void*, HANDLE) noexcept = nullptr;
    DWORD (*wait_thread)(void*, HANDLE) noexcept = nullptr;
    BOOL (*thread_exit_code)(void*, HANDLE, DWORD*) noexcept = nullptr;
    DWORD (*suspend_thread)(void*, HANDLE) noexcept = nullptr;
    DWORD (*resume_thread)(void*, HANDLE) noexcept = nullptr;
    BOOL (*get_context)(void*, HANDLE, CONTEXT*) noexcept = nullptr;
    BOOL (*set_context)(void*, HANDLE, const CONTEXT*) noexcept = nullptr;
    // Optional bounded remote read used to snapshot the hit stack. Models that
    // do not provide it simply report zero captured stack words.
    bool (*read_process)(void*, HANDLE, uintptr_t, void*, size_t) noexcept = nullptr;
    BOOL (*close_handle)(void*, HANDLE) noexcept = nullptr;
    DWORD (*last_error)(void*) noexcept = nullptr;
    // Opaque helpers such as Toolhelp may retain a failed snapshot close. Keep
    // their checked debt visible through adapters, without casting native context.
    size_t (*owned_handles)(void*) noexcept = nullptr;
    BOOL (*release_owned_handles)(void*) noexcept = nullptr;
    // Optional pre-attach snapshot. Tables without it keep the previous
    // post-attach capture semantics (no claimed pre-seed preservation).
    bool (*baseline_registers)(void*, DWORD, std::vector<DebugRegisterBaseline>&, std::string&) = nullptr;

    static DebugOps win32();
};

struct DebugProcessBinding {
    std::shared_ptr<void> sessionOwner;
    std::shared_ptr<void> processContext;
    std::shared_ptr<const DebugOps> ops;
    HANDLE process = nullptr;
    DWORD pid = 0;
    uint64_t sessionID = 0;
    const void* realm = nullptr; // native realm is null; fault models are isolated
    DWORD (*wait_process)(void*, HANDLE) noexcept = nullptr;
    DWORD (*process_error)(void*) noexcept = nullptr;
    uintptr_t bootstrapStart = 0; // independently resolved DbgUiRemoteBreakin
    uintptr_t bootstrapTrap = 0;  // independently resolved DbgBreakPoint
    void (*module_changed)(void*) noexcept = nullptr;
    void* moduleContext = nullptr;
};

enum class DebugPhase { Starting, Watching, Stopped, RecoveryPending, Released };

struct DebugControllerStatus {
    uint64_t recoveryID = 0;
    uint64_t sessionID = 0;
    DWORD pid = 0;
    DWORD workerThreadID = 0;
    DebugPhase phase = DebugPhase::Released;
    bool attached = false;
    bool eventOutstanding = false;
    bool byteRecoveryPending = false;
    bool workerAlive = false;
    bool orphaned = false;
    bool processExited = false;
    bool watchDrainPending = false;
    size_t ownedSuspensions = 0;
    size_t registerRestores = 0;
    size_t queuedWatchEvents = 0;
    size_t ownedHandles = 0;
    // Diagnostic: live armed threads whose restore was discharged because a
    // sticky terminal flag matched their reused numeric TID. Must stay zero.
    size_t liveTerminalDischarged = 0;
    // Diagnostic counters for every path that can clear DR0 ownership, plus the
    // ownership still outstanding at the moment a detach is attempted.
    size_t disarmByRestore = 0;
    size_t disarmByVerified = 0;
    size_t disarmByExit = 0;
    size_t disarmByTerminalEvent = 0;
    size_t disarmByProcessExit = 0;
    size_t armedAtDetach = 0;
    DWORD errorCode = ERROR_SUCCESS;
    // Set only when acquisition failed for a churn/timing reason (a thread set
    // changed or was mid-termination, or a bootstrap event timed out) while the
    // reservation was still unused. A caller may then release this reservation
    // and make a fresh one; it must never retry a work callback that may have
    // run, which this flag cannot signal because it is only set before work.
    bool retryableAcquire = false;
    std::string error;

    bool pending() const noexcept { return phase != DebugPhase::Released; }
};

struct DebugThreadView {
    DWORD tid = 0;
    CONTEXT context{};
};

struct DebugWatchSpec {
    uintptr_t address = 0;
    int size = 4;
    bool onWrite = true;
};

struct DebugHit {
    static constexpr size_t kStackWords = 4;
    uintptr_t rip = 0;
    uint32_t tid = 0;
    uint64_t count = 0;
    CONTEXT context{};
    uint64_t stack[kStackWords]{};
    uint8_t stackWords = 0;
};

// Complete and Refused both prove resumable bytes. RecoveryPending explicitly
// forbids continuation/detach until the pre-registered recovery work verifies
// rollback. Work is synchronous on the debugger-affine worker, never on the UI.
enum class DebugWorkResult { Complete, Refused, RecoveryPending };
using DebugStoppedWork = std::function<DebugWorkResult(const std::vector<DebugThreadView>&, std::string&)>;

// Raw remote execution cannot overlap a debugger barrier. Prepare its opaque
// owner before acquisition; completion/retry never replays the original work.
struct ProcessActivityBinding {
    std::shared_ptr<void> owner;
    DWORD (*wait_process)(void*) noexcept = nullptr;
    bool (*release)(void*, std::string&) = nullptr;
    size_t (*owned_handles)(void*) noexcept = nullptr;
    size_t (*remote_allocations)(void*) noexcept = nullptr;
    DWORD (*last_error)(void*) noexcept = nullptr;
};

struct ProcessActivityStatus {
    uint64_t recoveryID = 0;
    DWORD pid = 0;
    DebugPhase phase = DebugPhase::Released;
    bool processExited = false;
    bool countsKnown = false;
    size_t ownedHandles = 0;
    size_t remoteAllocations = 0;
    DWORD errorCode = ERROR_SUCCESS;
    std::string error;
    bool pending() const noexcept { return phase != DebugPhase::Released; }
};

// Serializes Target-mediated mutation against debugger reservation acquisition,
// including other attachments. Only the owning stopped worker may enter while
// reserved. The reservation registry must not be held across worker dispatch.
class DebugMutationLock {
public:
    DebugMutationLock(DWORD pid, const void* realm);
    explicit operator bool() const noexcept { return allowed_; }
    // Claims a Starting activity and drops the mutex on every outcome. The
    // initial producer must call complete_process_activity even on exceptions.
    uint64_t retain_activity(ProcessActivityBinding binding, std::string& error);
private:
    std::unique_lock<std::mutex> lock_;
    bool allowed_ = false;
    DWORD pid_ = 0;
    const void* realm_ = nullptr;
};

class DebugController {
public:
    static std::shared_ptr<DebugController> reserve(DebugProcessBinding binding, std::string& error);
    ~DebugController();
    DebugController(const DebugController&) = delete;
    DebugController& operator=(const DebugController&) = delete;

    bool start_watch(DebugWatchSpec spec, std::string& error);
    bool run_stopped(DebugStoppedWork work, DebugStoppedWork recovery, std::string& error);
    // False retains the worker, reservation and each exact release obligation.
    // Success acknowledges only after sessionOwner and recovery captures are
    // dropped outside registry/controller locks, so Target transitions can drain.
    bool stop(std::string* error = nullptr);
    bool retry(std::string* error = nullptr);
    DebugControllerStatus status() const;
    std::vector<DebugHit> hits() const;
    void orphan() noexcept;

private:
    friend class DebugMutationLock;
    friend bool debugger_process_reserved(DWORD pid, const void* realm);
    friend std::vector<DebugControllerStatus> orphaned_debugger_recoveries();
    friend bool retry_orphaned_debugger_recovery(uint64_t recoveryID, std::string* error);
    friend bool complete_process_activity(uint64_t recoveryID, std::string* error);
    friend bool retry_process_activity(uint64_t recoveryID, std::string* error);
    friend std::vector<ProcessActivityStatus> process_activity_recoveries();
    struct Impl;
    explicit DebugController(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
    std::shared_ptr<Impl> impl_;
};

std::vector<DebugControllerStatus> orphaned_debugger_recoveries();
bool retry_orphaned_debugger_recovery(uint64_t recoveryID, std::string* error = nullptr);
bool debugger_process_reserved(DWORD pid, const void* realm = nullptr);
bool complete_process_activity(uint64_t recoveryID, std::string* error = nullptr);
bool retry_process_activity(uint64_t recoveryID, std::string* error = nullptr);
std::vector<ProcessActivityStatus> process_activity_recoveries();

} // namespace hx
