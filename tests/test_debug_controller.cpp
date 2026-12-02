#include "test_debug_controller.hpp"
#include "../tool/debug_controller.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {

using hx::DebugController;
using hx::DebugControllerStatus;
using hx::DebugPhase;
using hx::DebugStoppedWork;
using hx::DebugThreadView;
using hx::DebugWorkResult;
using Check = std::function<void(bool, const std::string&)>;

constexpr DWORD kPID = 7301;
constexpr DWORD kFirstTID = 7311;
constexpr DWORD kSecondTID = 7312;
constexpr DWORD kBootstrapTID = 7399;
constexpr uintptr_t kBootstrapStart = 0x180001000;
constexpr uintptr_t kBootstrapTrap = 0x180002000;
constexpr uintptr_t kWatchAddress = 0x150002000;
constexpr uintptr_t kCodeAddress = 0x140001000;

enum class Op : size_t {
    Attach, Kill, Break, Wait, Snapshot, Open, ThreadPID, ThreadID, ThreadWait,
    Suspend, Resume, Get, Set, Continue, Detach, Close, ProcessWait, OpaqueCount, OpaqueRelease, Count
};

const char* op_name(Op op) {
    switch (op) {
    case Op::Attach: return "attach";
    case Op::Kill: return "kill-on-exit(FALSE)";
    case Op::Break: return "break";
    case Op::Wait: return "wait-event";
    case Op::Snapshot: return "snapshot";
    case Op::Open: return "open-thread";
    case Op::ThreadPID: return "thread-pid";
    case Op::ThreadID: return "thread-id";
    case Op::ThreadWait: return "thread-wait";
    case Op::Suspend: return "suspend";
    case Op::Resume: return "resume";
    case Op::Get: return "get-context";
    case Op::Set: return "set-context";
    case Op::Continue: return "continue";
    case Op::Detach: return "detach";
    case Op::Close: return "close";
    case Op::ProcessWait: return "process-wait";
    case Op::OpaqueCount: return "opaque-owned-count";
    case Op::OpaqueRelease: return "opaque-owned-release";
    default: return "unknown";
    }
}

bool same_debug_registers(const CONTEXT& a, const CONTEXT& b) {
    return a.Dr0 == b.Dr0 && a.Dr1 == b.Dr1 && a.Dr2 == b.Dr2 && a.Dr3 == b.Dr3 &&
           a.Dr6 == b.Dr6 && a.Dr7 == b.Dr7;
}

void copy_debug_registers(CONTEXT& to, const CONTEXT& from) {
    to.Dr0 = from.Dr0;
    to.Dr1 = from.Dr1;
    to.Dr2 = from.Dr2;
    to.Dr3 = from.Dr3;
    to.Dr6 = from.Dr6;
    to.Dr7 = from.Dr7;
}

uintptr_t rip(const CONTEXT& context) {
#if defined(_M_X64) || defined(__x86_64__)
    return static_cast<uintptr_t>(context.Rip);
#else
    return static_cast<uintptr_t>(context.Eip);
#endif
}

void set_rip(CONTEXT& context, uintptr_t address) {
#if defined(_M_X64) || defined(__x86_64__)
    context.Rip = address;
#else
    context.Eip = static_cast<DWORD>(address);
#endif
}

void set_stack(CONTEXT& context, uintptr_t address) {
#if defined(_M_X64) || defined(__x86_64__)
    context.Rsp = address;
#else
    context.Esp = static_cast<DWORD>(address);
#endif
}

// This model owns real state transitions, not permission shortcuts. In
// particular a successful wait establishes a barrier, failed Set can mutate,
// and a failed Continue keeps the complete event tied to the same worker.
struct Model : std::enable_shared_from_this<Model> {
    struct Fault {
        size_t nth = 0;
        bool persistent = false;
        bool sideEffect = false;
        DWORD error = ERROR_ACCESS_DENIED;
    };
    struct Thread {
        DWORD tid = 0;
        DWORD pid = kPID;
        uint64_t generation = 0;
        DWORD initialSuspensions = 0;
        DWORD suspensions = 0;
        size_t increments = 0;
        size_t decrements = 0;
        bool exited = false;
        bool terminating = false;
        bool uncertainRegisters = false;
        bool debuggerBreakThread = false;
        bool releaseStepQueued = false;
        CONTEXT original{};
        CONTEXT context{};
    };
    enum class HandleKind { ProcessLease, OwnedThread, EventProcess, EventThread, EventFile, Snapshot };
    struct Handle {
        HandleKind kind = HandleKind::ProcessLease;
        size_t thread = 0;
        bool open = true;
        bool delivered = false;
    };
    struct Trace {
        Op op = Op::Attach;
        std::thread::id worker;
        size_t number = 0;
    };
    struct Continuation {
        DEBUG_EVENT event{};
        DWORD status = 0;
        bool success = false;
        std::thread::id worker;
    };
    struct Lease {
        std::shared_ptr<Model> model;
        HANDLE handle = nullptr;
        ~Lease() {
            std::lock_guard lock(model->mutex);
            static_cast<Handle*>(handle)->open = false;
            ++model->leaseCloses;
            model->cv.notify_all();
        }
    };

    std::mutex mutex;
    std::condition_variable cv;
    std::array<Fault, static_cast<size_t>(Op::Count)> faults{};
    std::array<size_t, static_cast<size_t>(Op::Count)> calls{};
    std::vector<Thread> threads;
    std::vector<Handle> handles;
    std::vector<DEBUG_EVENT> initial;
    std::vector<DEBUG_EVENT> queued;
    std::vector<DEBUG_EVENT> delayedWatchEvents;
    std::vector<Trace> trace;
    std::vector<Continuation> continuations;
    size_t queuePosition = 0;
    bool attached = false;
    bool killOnExit = true;
    bool outstanding = false;
    bool exited = false;
    bool bytesSafe = true;
    bool unsafeContinuation = false;
    bool unsafeMutation = false;
    bool wrongClose = false;
    bool wrongAffinity = false;
    bool wrongIdentity = false;
    bool incompleteContext = false;
    bool unknownIP = false;
    bool unknownStack = false;
    bool duplicateSnapshot = false;
    bool changingSnapshot = false;
    bool omittedBootstrap = false;
    bool throwSnapshot = false;
    bool exitAtAttach = false;
    bool signalProcessAfterExitContinue = true;
    bool signalThreadsAtTerminalWait = true;
    bool signalThreadsAfterTerminalContinue = true;
    DWORD processWait = WAIT_TIMEOUT;
    DWORD lastError = ERROR_SUCCESS;
    DWORD timeoutError = ERROR_SEM_TIMEOUT;
    DWORD nextTID = 7400;
    size_t leaseCloses = 0;
    size_t moduleChanges = 0;
    size_t workCalls = 0;
    size_t recoveryCalls = 0;
    bool recoveryAllowed = true;
    std::thread::id debuggerWorker;
    DEBUG_EVENT held{};
    HANDLE snapshotHandle = nullptr;
    std::weak_ptr<const hx::DebugOps> ops;

    Model() {
        threads.reserve(512);
        handles.reserve(8192);
        initial.reserve(32);
        queued.reserve(4096);
        delayedWatchEvents.reserve(8);
        trace.reserve(32768);
        continuations.reserve(4096);
        add_thread(kFirstTID, 2);
        add_thread(kSecondTID, 0);
        add_thread(kBootstrapTID, 0);
        default_events();
    }

    HANDLE make_handle(HandleKind kind, size_t thread = 0) {
        if (handles.size() == handles.capacity()) throw std::bad_alloc();
        handles.push_back(Handle{kind, thread, true, kind == HandleKind::OwnedThread || kind == HandleKind::Snapshot});
        return &handles.back();
    }

    size_t add_thread(DWORD tid, DWORD suspended) {
        if (threads.size() == threads.capacity()) throw std::bad_alloc();
        Thread thread;
        thread.tid = tid;
        thread.generation = threads.size() + 1;
        thread.initialSuspensions = suspended;
        thread.suspensions = suspended;
        thread.context.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
        thread.context.Dr0 = 0x151000000 + static_cast<uintptr_t>(tid) * 8;
        thread.context.Dr1 = 0x152000000 + tid;
        thread.context.Dr2 = 0x153000000 + tid;
        thread.context.Dr3 = 0x154000000 + tid;
        thread.context.Dr6 = 0xffff0ff0;
        thread.context.Dr7 = 0x400 | (1 << 2) | (3 << 20);
        thread.context.EFlags = 0x202;
#if defined(_M_X64) || defined(__x86_64__)
        thread.context.Rax = tid;
        thread.context.Rbx = tid + 1;
        thread.context.Rcx = tid + 2;
        thread.context.Rdx = tid + 3;
        thread.context.Rsp = 0x160000000 + static_cast<uintptr_t>(tid) * 256;
#else
        thread.context.Eax = tid;
        thread.context.Esp = 0x60000000 + tid * 256;
#endif
        set_rip(thread.context, kCodeAddress + static_cast<uintptr_t>(tid) * 16);
        thread.original = thread.context;
        threads.push_back(thread);
        return threads.size() - 1;
    }

    size_t find_thread(DWORD tid) const {
        for (size_t i = threads.size(); i != 0; --i)
            if (threads[i - 1].tid == tid && !threads[i - 1].exited) return i - 1;
        return threads.size();
    }

    DEBUG_EVENT simple_event(DWORD code, DWORD tid) {
        DEBUG_EVENT event{};
        event.dwDebugEventCode = code;
        event.dwProcessId = kPID;
        event.dwThreadId = tid;
        return event;
    }

    DEBUG_EVENT create_thread_event(DWORD tid, uintptr_t start) {
        auto event = simple_event(CREATE_THREAD_DEBUG_EVENT, tid);
        size_t index = find_thread(tid);
        event.u.CreateThread.hThread = make_handle(HandleKind::EventThread, index);
        event.u.CreateThread.lpStartAddress = reinterpret_cast<LPTHREAD_START_ROUTINE>(start);
        event.u.CreateThread.lpThreadLocalBase = reinterpret_cast<void*>(0x170000000 + tid);
        return event;
    }

    DEBUG_EVENT exception_event(DWORD tid, DWORD code, uintptr_t address, DWORD firstChance = 1) {
        auto event = simple_event(EXCEPTION_DEBUG_EVENT, tid);
        event.u.Exception.dwFirstChance = firstChance;
        event.u.Exception.ExceptionRecord.ExceptionCode = code;
        event.u.Exception.ExceptionRecord.ExceptionAddress = reinterpret_cast<void*>(address);
        event.u.Exception.ExceptionRecord.ExceptionFlags = 0;
        return event;
    }

    void default_events() {
        initial.clear();
        auto create = simple_event(CREATE_PROCESS_DEBUG_EVENT, kFirstTID);
        create.u.CreateProcessInfo.hFile = make_handle(HandleKind::EventFile);
        create.u.CreateProcessInfo.hProcess = make_handle(HandleKind::EventProcess);
        create.u.CreateProcessInfo.hThread = make_handle(HandleKind::EventThread, 0);
        create.u.CreateProcessInfo.lpStartAddress = reinterpret_cast<LPTHREAD_START_ROUTINE>(kCodeAddress);
        create.u.CreateProcessInfo.lpBaseOfImage = reinterpret_cast<void*>(kCodeAddress - 0x1000);
        create.u.CreateProcessInfo.dwDebugInfoFileOffset = 0x1234;
        create.u.CreateProcessInfo.nDebugInfoSize = 0x56;
        initial.push_back(create);
        initial.push_back(create_thread_event(kBootstrapTID, kBootstrapStart));
        initial.push_back(exception_event(kBootstrapTID, EXCEPTION_BREAKPOINT, kBootstrapTrap));
    }

    bool record(Op operation, bool affine = true) {
        auto index = static_cast<size_t>(operation);
        size_t number = ++calls[index];
        if (trace.size() < trace.capacity()) trace.push_back(Trace{operation, std::this_thread::get_id(), number});
        else { lastError = ERROR_NOT_ENOUGH_MEMORY; return true; }
        if (affine) {
            if (debuggerWorker == std::thread::id{}) debuggerWorker = std::this_thread::get_id();
            else if (debuggerWorker != std::this_thread::get_id()) wrongAffinity = true;
        }
        cv.notify_all();
        auto fault = faults[index];
        if (fault.nth && (number == fault.nth || (fault.persistent && number >= fault.nth))) {
            lastError = fault.error;
            return true;
        }
        return false;
    }

    Handle* valid(HANDLE value) {
        auto* handle = static_cast<Handle*>(value);
        auto found = std::find_if(handles.begin(), handles.end(), [&](Handle& item) { return &item == handle; });
        if (found == handles.end() || !found->open) { lastError = ERROR_INVALID_HANDLE; return nullptr; }
        return &*found;
    }

    Thread* owned_thread(HANDLE value) {
        auto* handle = valid(value);
        if (!handle || handle->kind != HandleKind::OwnedThread || handle->thread >= threads.size()) {
            lastError = ERROR_INVALID_HANDLE;
            return nullptr;
        }
        return &threads[handle->thread];
    }

    static Model& self(void* context) { return *static_cast<Model*>(context); }

    static BOOL attach(void* context, DWORD pid) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Attach)) return FALSE;
        if (pid != kPID || m.attached || m.exited) { m.lastError = ERROR_INVALID_PARAMETER; return FALSE; }
        m.attached = true;
        m.killOnExit = true;
        m.queued.clear();
        m.queuePosition = 0;
        for (const auto& event : m.initial) m.queued.push_back(event);
        if (m.exitAtAttach) { m.exited = true; m.processWait = WAIT_OBJECT_0; }
        return TRUE;
    }

    static BOOL detach(void* context, DWORD pid) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Detach)) return FALSE;
        if (pid != kPID || !m.attached || m.outstanding || !m.bytesSafe) {
            m.unsafeContinuation = true; m.lastError = ERROR_INVALID_STATE; return FALSE;
        }
        for (const auto& thread : m.threads) if (!thread.exited && thread.uncertainRegisters) {
            m.unsafeContinuation = true; m.lastError = ERROR_INVALID_STATE; return FALSE;
        }
        m.attached = false;
        return TRUE;
    }

    static BOOL kill(void* context, BOOL value) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Kill)) return FALSE;
        if (value != FALSE) { m.unsafeContinuation = true; m.lastError = ERROR_INVALID_PARAMETER; return FALSE; }
        m.killOnExit = false;
        return TRUE;
    }

    static BOOL break_process(void* context, HANDLE process) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Break)) return FALSE;
        auto* handle = m.valid(process);
        if (!handle || handle->kind != HandleKind::ProcessLease || !m.attached || m.exited) return FALSE;
        try {
            DWORD tid = m.nextTID++;
            m.threads[m.add_thread(tid, 0)].debuggerBreakThread = true;
            m.queued.push_back(m.create_thread_event(tid, kBootstrapStart));
            m.queued.push_back(m.exception_event(tid, EXCEPTION_BREAKPOINT, kBootstrapTrap));
            for (const auto& event : m.delayedWatchEvents) m.queued.push_back(event);
            m.delayedWatchEvents.clear();
            m.cv.notify_all();
            return TRUE;
        } catch (...) { m.lastError = ERROR_NOT_ENOUGH_MEMORY; return FALSE; }
    }

    static BOOL wait_event(void* context, DEBUG_EVENT* output, DWORD timeout) noexcept {
        auto& m = self(context);
        std::unique_lock lock(m.mutex);
        if (m.record(Op::Wait)) return FALSE;
        if (!m.attached || m.outstanding) { m.lastError = ERROR_INVALID_STATE; return FALSE; }
        if (m.queuePosition == m.queued.size()) {
            m.cv.wait_for(lock, std::chrono::milliseconds(timeout), [&] {
                return m.queuePosition != m.queued.size();
            });
        }
        if (m.queuePosition == m.queued.size()) { m.lastError = m.timeoutError; return FALSE; }
        m.held = m.queued[m.queuePosition++];
        m.outstanding = true;
        HANDLE file = m.held.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT ? m.held.u.CreateProcessInfo.hFile :
                      m.held.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT ? m.held.u.LoadDll.hFile : nullptr;
        if (file) if (auto* handle = m.valid(file)) handle->delivered = true;
        if (m.held.dwDebugEventCode == EXCEPTION_DEBUG_EVENT &&
            m.held.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP &&
            m.held.u.Exception.ExceptionRecord.NumberParameters == 2) {
            size_t index = m.find_thread(m.held.dwThreadId);
            if (index < m.threads.size()) {
                set_rip(m.threads[index].context, m.held.u.Exception.ExceptionRecord.ExceptionInformation[0]);
                m.threads[index].context.Dr6 = m.held.u.Exception.ExceptionRecord.ExceptionInformation[1];
            }
        }
        if (m.held.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT) {
            size_t index = m.find_thread(m.held.dwThreadId);
            if (index < m.threads.size()) {
                m.threads[index].terminating = true;
                if (m.signalThreadsAtTerminalWait) m.threads[index].exited = true;
            }
        }
        if (m.held.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT)
            for (auto& thread : m.threads) {
                thread.terminating = true;
                if (m.signalThreadsAtTerminalWait) thread.exited = true;
            }
        *output = m.held;
        m.cv.notify_all();
        return TRUE;
    }

    static BOOL continue_event(void* context, DWORD pid, DWORD tid, DWORD status) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        bool failure = m.record(Op::Continue);
        bool identity = m.outstanding && pid == m.held.dwProcessId && tid == m.held.dwThreadId;
        if (!identity) { m.wrongIdentity = true; m.lastError = ERROR_INVALID_DATA; failure = true; }
        if (!m.bytesSafe && !m.exited) { m.unsafeContinuation = true; m.lastError = ERROR_INVALID_STATE; failure = true; }
        bool terminal = m.held.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT || m.held.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT;
        for (const auto& thread : m.threads) if (!thread.exited && !thread.terminating && thread.uncertainRegisters &&
            (!terminal || thread.increments == thread.decrements)) {
            m.unsafeContinuation = true; m.lastError = ERROR_INVALID_STATE; failure = true;
        }
        if (m.continuations.size() < m.continuations.capacity())
            m.continuations.push_back(Continuation{m.held, status, !failure, std::this_thread::get_id()});
        if (failure) return FALSE;
        if (m.held.dwDebugEventCode == EXCEPTION_DEBUG_EVENT && m.held.u.Exception.dwFirstChance == 1 &&
            m.held.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT &&
            reinterpret_cast<uintptr_t>(m.held.u.Exception.ExceptionRecord.ExceptionAddress) == kBootstrapTrap) {
            const size_t index = m.find_thread(tid);
            if (index < m.threads.size() && m.threads[index].debuggerBreakThread && !m.threads[index].suspensions) {
                if (m.queued.size() == m.queued.capacity()) { m.lastError = ERROR_NOT_ENOUGH_MEMORY; return FALSE; }
                m.queued.push_back(m.simple_event(EXIT_THREAD_DEBUG_EVENT, tid));
            }
        }
        m.outstanding = false;
        if (terminal && m.signalThreadsAfterTerminalContinue) {
            for (auto& thread : m.threads)
                if (m.held.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT || m.held.dwThreadId == thread.tid)
                    thread.exited = true;
        }
        if (m.held.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT && m.signalProcessAfterExitContinue) {
            m.exited = true;
            m.processWait = WAIT_OBJECT_0;
            m.attached = false;
        }
        m.cv.notify_all();
        return TRUE;
    }

    static bool snapshot(void* context, DWORD pid, std::vector<DWORD>& output) {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.throwSnapshot) { m.record(Op::Snapshot); throw std::runtime_error("snapshot fault"); }
        bool failure = m.record(Op::Snapshot);
        DWORD error = m.lastError;
        if (m.snapshotHandle && !m.close_snapshot()) return false;
        m.snapshotHandle = m.make_handle(HandleKind::Snapshot);
        if (failure) {
            output.clear();
            output.push_back(kFirstTID); // A partial result must never be admitted.
            m.close_snapshot();
            m.lastError = error;
            return false;
        }
        if (pid != kPID || !m.outstanding) { m.unsafeMutation = true; m.lastError = ERROR_INVALID_STATE; return false; }
        output.clear();
        for (const auto& thread : m.threads) if (!thread.exited && !(m.omittedBootstrap && thread.tid == kBootstrapTID))
            output.push_back(thread.tid);
        if (m.duplicateSnapshot) output.push_back(kFirstTID);
        if (m.changingSnapshot && m.calls[static_cast<size_t>(Op::Snapshot)] == 2 && output.size() > 1)
            output.pop_back();
        return m.close_snapshot();
    }

    bool close_snapshot() {
        if (!snapshotHandle) return true;
        if (record(Op::Close)) return false;
        static_cast<Handle*>(snapshotHandle)->open = false;
        snapshotHandle = nullptr;
        return true;
    }

    static size_t owned_extra_handles(void* context) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        m.record(Op::OpaqueCount);
        return m.snapshotHandle ? 1 : 0;
    }

    static BOOL release_extra_handles(void* context) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::OpaqueRelease)) return FALSE;
        return m.close_snapshot() ? TRUE : FALSE;
    }

    static HANDLE open_thread(void* context, DWORD tid) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Open)) return nullptr;
        size_t index = m.find_thread(tid);
        if (index == m.threads.size()) { m.lastError = ERROR_INVALID_PARAMETER; return nullptr; }
        try { return m.make_handle(HandleKind::OwnedThread, index); }
        catch (...) { m.lastError = ERROR_NOT_ENOUGH_MEMORY; return nullptr; }
    }

    static DWORD thread_pid(void* context, HANDLE handle) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::ThreadPID)) return 0;
        auto* thread = m.owned_thread(handle);
        return thread ? thread->pid : 0;
    }

    static DWORD thread_id(void* context, HANDLE handle) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::ThreadID)) return 0;
        auto* thread = m.owned_thread(handle);
        return thread ? thread->tid : 0;
    }

    static DWORD wait_thread(void* context, HANDLE handle) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::ThreadWait)) return WAIT_FAILED;
        auto* thread = m.owned_thread(handle);
        if (!thread) return WAIT_FAILED;
        return thread->exited || m.exited ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }

    static BOOL thread_exit_code(void* context, HANDLE handle, DWORD* code) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        auto* thread = m.owned_thread(handle);
        if (!thread || !code) { m.lastError = ERROR_INVALID_HANDLE; return FALSE; }
        *code = thread->exited || m.exited ? 0 : STILL_ACTIVE;
        return TRUE;
    }

    static DWORD suspend(void* context, HANDLE handle) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Suspend)) return DWORD(-1);
        auto* thread = m.owned_thread(handle);
        if (!thread || thread->exited) { m.lastError = ERROR_INVALID_HANDLE; return DWORD(-1); }
        if (!m.outstanding) { m.unsafeMutation = true; m.lastError = ERROR_INVALID_STATE; return DWORD(-1); }
        ++thread->increments;
        return thread->suspensions++;
    }

    static DWORD resume(void* context, HANDLE handle) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Resume)) return DWORD(-1);
        auto* thread = m.owned_thread(handle);
        if (!thread || thread->exited) { m.lastError = ERROR_INVALID_HANDLE; return DWORD(-1); }
        if (thread->increments == thread->decrements || !thread->suspensions) {
            m.unsafeMutation = true; m.lastError = ERROR_INVALID_STATE; return DWORD(-1);
        }
        ++thread->decrements;
        const DWORD previous = thread->suspensions--;
        if (!thread->suspensions && (thread->context.EFlags & 0x100) && !thread->releaseStepQueued) {
            if (m.queued.size() == m.queued.capacity()) { m.lastError = ERROR_NOT_ENOUGH_MEMORY; return DWORD(-1); }
            auto event = m.exception_event(thread->tid, EXCEPTION_SINGLE_STEP, rip(thread->context) + 1);
            event.u.Exception.ExceptionRecord.NumberParameters = 2;
            event.u.Exception.ExceptionRecord.ExceptionInformation[0] = rip(thread->context) + 1;
            event.u.Exception.ExceptionRecord.ExceptionInformation[1] = thread->context.Dr6 | 0x4000;
            m.queued.push_back(event);
            thread->releaseStepQueued = true;
        }
        return previous;
    }

    static BOOL get(void* context, HANDLE handle, CONTEXT* output) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Get)) return FALSE;
        auto* thread = m.owned_thread(handle);
        if (!thread || thread->exited || thread->terminating || (!m.outstanding && thread->increments == thread->decrements)) {
            m.unsafeMutation = true; m.lastError = ERROR_INVALID_STATE; return FALSE;
        }
        DWORD flags = output->ContextFlags;
        *output = thread->context;
        output->ContextFlags = m.incompleteContext ? CONTEXT_CONTROL : flags;
        if (m.unknownIP) set_rip(*output, 0);
        if (m.unknownStack) set_stack(*output, 0);
        return TRUE;
    }

    static BOOL set(void* context, HANDLE handle, const CONTEXT* input) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        bool failure = m.record(Op::Set);
        auto* thread = m.owned_thread(handle);
        if (!thread || thread->exited || thread->terminating || (!m.outstanding && thread->increments == thread->decrements)) {
            m.unsafeMutation = true; m.lastError = ERROR_INVALID_STATE; return FALSE;
        }
        auto fault = m.faults[static_cast<size_t>(Op::Set)];
        if (!failure || fault.sideEffect) {
            if ((input->ContextFlags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS)
                copy_debug_registers(thread->context, *input);
            if ((input->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
                thread->context.EFlags = input->EFlags;
                set_rip(thread->context, rip(*input));
                if (!(input->EFlags & 0x100)) thread->releaseStepQueued = false;
            }
        }
        if (failure) thread->uncertainRegisters = true;
        else if (same_debug_registers(thread->context, thread->original) ||
                 (thread->context.Dr0 == 0 && (thread->context.Dr7 & 3) == 1)) thread->uncertainRegisters = false;
        return failure ? FALSE : TRUE;
    }

    static BOOL close(void* context, HANDLE value) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::Close)) return FALSE;
        auto* handle = m.valid(value);
        if (!handle) return FALSE;
        if (handle->kind != HandleKind::OwnedThread && handle->kind != HandleKind::EventFile) {
            m.wrongClose = true; m.lastError = ERROR_INVALID_HANDLE; return FALSE;
        }
        handle->open = false;
        m.cv.notify_all();
        return TRUE;
    }

    static DWORD last_error(void* context) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        return m.lastError;
    }

    static DWORD wait_process(void* context, HANDLE value) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        if (m.record(Op::ProcessWait, false)) return WAIT_FAILED;
        auto* handle = m.valid(value);
        if (!handle || handle->kind != HandleKind::ProcessLease) return WAIT_FAILED;
        return m.exited ? WAIT_OBJECT_0 : m.processWait;
    }

    static void module_changed(void* context) noexcept {
        auto& m = self(context);
        std::lock_guard lock(m.mutex);
        ++m.moduleChanges;
    }

    hx::DebugProcessBinding binding(uint64_t session, const void* realm = nullptr) {
        auto table = ops.lock();
        if (!table) {
            auto created = std::make_shared<hx::DebugOps>();
            created->context = shared_from_this();
            created->attach = attach;
            created->detach = detach;
            created->kill_on_exit = kill;
            created->break_process = break_process;
            created->wait_event = wait_event;
            created->continue_event = continue_event;
            created->snapshot_threads = snapshot;
            created->open_thread = open_thread;
            created->thread_pid = thread_pid;
            created->thread_id = thread_id;
            created->wait_thread = wait_thread;
            created->thread_exit_code = thread_exit_code;
            created->suspend_thread = suspend;
            created->resume_thread = resume;
            created->get_context = get;
            created->set_context = set;
            created->close_handle = close;
            created->last_error = last_error;
            created->owned_handles = owned_extra_handles;
            created->release_owned_handles = release_extra_handles;
            table = created;
            ops = table;
        }
        auto lease = std::make_shared<Lease>();
        lease->model = shared_from_this();
        {
            std::lock_guard lock(mutex);
            lease->handle = make_handle(HandleKind::ProcessLease);
        }
        hx::DebugProcessBinding result;
        result.sessionOwner = lease;
        result.processContext = shared_from_this();
        result.ops = std::move(table);
        result.process = lease->handle;
        result.pid = kPID;
        result.sessionID = session;
        result.realm = realm ? realm : this;
        result.wait_process = wait_process;
        result.process_error = last_error;
        result.bootstrapStart = kBootstrapStart;
        result.bootstrapTrap = kBootstrapTrap;
        result.module_changed = module_changed;
        result.moduleContext = this;
        return result;
    }

    void inject(Op op, size_t offset = 1, bool persistent = false, bool sideEffect = false,
                DWORD error = ERROR_ACCESS_DENIED) {
        std::lock_guard lock(mutex);
        auto index = static_cast<size_t>(op);
        faults[index] = Fault{calls[index] + offset, persistent, sideEffect, error};
    }

    void repair() {
        std::lock_guard lock(mutex);
        faults = {};
        processWait = exited ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
        incompleteContext = false;
        unknownIP = false;
        unknownStack = false;
        duplicateSnapshot = false;
        changingSnapshot = false;
        omittedBootstrap = false;
        throwSnapshot = false;
        recoveryAllowed = true;
        for (auto& thread : threads) thread.pid = kPID;
        cv.notify_all();
    }

    size_t count(Op op) {
        std::lock_guard lock(mutex);
        return calls[static_cast<size_t>(op)];
    }

    size_t owned_handles() {
        std::lock_guard lock(mutex);
        return static_cast<size_t>(std::count_if(handles.begin(), handles.end(), [](const Handle& handle) {
            return handle.open && handle.delivered &&
                   (handle.kind == HandleKind::OwnedThread || handle.kind == HandleKind::EventFile ||
                    handle.kind == HandleKind::Snapshot);
        }));
    }

    bool balanced() {
        std::lock_guard lock(mutex);
        for (const auto& thread : threads) if (!thread.exited &&
            (thread.suspensions != thread.initialSuspensions || thread.increments != thread.decrements ||
              !same_debug_registers(thread.context, thread.original) ||
              ((thread.context.EFlags ^ thread.original.EFlags) & 0x100))) return false;
        return !wrongClose && !wrongIdentity && !wrongAffinity && !unsafeContinuation && !unsafeMutation;
    }

    bool wait_for(Op op, size_t count, std::chrono::milliseconds timeout = std::chrono::seconds(2)) {
        std::unique_lock lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return calls[static_cast<size_t>(op)] >= count; });
    }

    void queue(DEBUG_EVENT event) {
        std::lock_guard lock(mutex);
        queued.push_back(event);
        cv.notify_all();
    }

    DebugStoppedWork safe_recovery() {
        return [model = shared_from_this()](const std::vector<DebugThreadView>&, std::string& error) {
            std::lock_guard lock(model->mutex);
            ++model->recoveryCalls;
            if (!model->outstanding || std::this_thread::get_id() != model->debuggerWorker) {
                model->unsafeMutation = true;
                return DebugWorkResult::RecoveryPending;
            }
            if (!model->recoveryAllowed) { error = "controlled recovery refusal"; return DebugWorkResult::RecoveryPending; }
            model->bytesSafe = true;
            return DebugWorkResult::Complete;
        };
    }
};

std::atomic<uint64_t> nextSession{1};

struct Fixture {
    std::shared_ptr<Model> model = std::make_shared<Model>();
    std::shared_ptr<DebugController> controller;
    std::weak_ptr<void> lease;
    const void* realm = nullptr;
    std::string error;

    bool reserve() {
        auto binding = model->binding(nextSession.fetch_add(1), realm);
        lease = binding.sessionOwner;
        controller = DebugController::reserve(std::move(binding), error);
        return !!controller;
    }

    bool complete() {
        return controller && controller->run_stopped([model = model](const std::vector<DebugThreadView>&, std::string&) {
            std::lock_guard lock(model->mutex);
            ++model->workCalls;
            return DebugWorkResult::Complete;
        }, model->safe_recovery(), error);
    }

    bool cleanup() {
        if (!controller) return true;
        model->repair();
        for (int i = 0; i < 4; ++i) if (controller->stop(&error)) return true;
        // Only this fixture's model process can be ended during test cleanup.
        {
            std::lock_guard lock(model->mutex);
            model->exited = true;
            model->processWait = WAIT_OBJECT_0;
            model->bytesSafe = true;
            for (auto& thread : model->threads) thread.exited = true;
        }
        return controller->retry(&error);
    }

    ~Fixture() { cleanup(); }
};

bool await_status(const std::shared_ptr<DebugController>& controller,
                  const std::function<bool(const DebugControllerStatus&)>& predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do {
        if (predicate(controller->status())) return true;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate(controller->status());
}

bool stopped_views(Model& model, const std::vector<DebugThreadView>& views) {
    if (!model.outstanding || !model.attached || std::this_thread::get_id() != model.debuggerWorker) return false;
    size_t live = 0;
    for (const auto& thread : model.threads) if (!thread.exited) {
        ++live;
        auto view = std::find_if(views.begin(), views.end(), [&](const DebugThreadView& value) {
            return value.tid == thread.tid;
        });
        if (view == views.end() || thread.suspensions != thread.initialSuspensions + 1 ||
            thread.increments != 1 || thread.decrements != 0 ||
            (view->context.ContextFlags & (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)) !=
                (CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS) || rip(view->context) != rip(thread.context) ||
            !same_debug_registers(view->context, thread.original)) return false;
    }
    return views.size() == live;
}

void test_acquisition_faults(const Check& check) {
    struct Case { Op op; size_t nth; };
    const Case cases[] = {
        {Op::Attach, 1}, {Op::Kill, 1}, {Op::Wait, 1}, {Op::Wait, 2},
        {Op::Snapshot, 1}, {Op::Snapshot, 2}, {Op::Open, 1}, {Op::Open, 2}, {Op::Open, 3},
        {Op::ThreadPID, 1}, {Op::ThreadID, 1}, {Op::ThreadWait, 1}, {Op::ThreadWait, 4},
        {Op::Suspend, 1}, {Op::Suspend, 2}, {Op::Suspend, 3},
        {Op::Get, 1}, {Op::Get, 2}, {Op::Get, 3},
        {Op::Continue, 1}, {Op::Continue, 2}, {Op::ProcessWait, 1}, {Op::ProcessWait, 2},
        {Op::ProcessWait, 5}, {Op::Close, 1}, {Op::Close, 2}, {Op::Close, 3}
    };
    for (const auto& fault : cases) {
        Fixture f;
        std::string label = std::string("debug-controller: acquisition ") + op_name(fault.op) + " #" + std::to_string(fault.nth);
        check(f.reserve(), label + " reserves before acquisition");
        if (!f.controller) continue;
        f.model->inject(fault.op, fault.nth);
        check(!f.complete() && f.model->workCalls == 0, label + " never invokes publication work");
        auto status = f.controller->status();
        check(status.errorCode != ERROR_SUCCESS && !f.error.empty(), label + " reports the captured operation error");
        check(status.phase == DebugPhase::Released || (status.pending() && status.workerAlive),
              label + " retains its durable worker whenever acquisition owns debt");
        check(f.cleanup() && f.model->balanced() && f.model->owned_handles() == 0,
              label + " retries on the same worker and restores only owned counts/handles");
    }
}

void test_snapshot_refusals(const Check& check) {
    for (int kind = 0; kind < 8; ++kind) {
        Fixture f;
        check(f.reserve(), "debug-controller: incomplete-state fixture reserves");
        if (!f.controller) continue;
        {
            std::lock_guard lock(f.model->mutex);
            f.model->duplicateSnapshot = kind == 0;
            f.model->changingSnapshot = kind == 1;
            f.model->omittedBootstrap = kind == 2;
            f.model->incompleteContext = kind == 3;
            f.model->throwSnapshot = kind == 4;
            if (kind == 5) f.model->threads[1].pid = kPID + 1;
            f.model->unknownIP = kind == 6;
            f.model->unknownStack = kind == 7;
        }
        check(!f.complete() && f.model->workCalls == 0 && f.controller->status().pending(),
              "debug-controller: duplicate/reconciled/omitted/incomplete/thrown/wrong-identity/unknown-control state refuses work");
        check(f.model->count(Op::Set) == 0, "debug-controller: incomplete acquisition never mutates debug registers");
        check(f.cleanup() && f.model->balanced() && f.model->owned_handles() == 0,
              "debug-controller: incomplete acquisition releases independent exact obligations after repair");
    }
}

void test_byte_recovery(const Check& check) {
    Fixture f;
    check(f.reserve(), "debug-controller: unsafe-byte fixture reserves");
    if (!f.controller) return;
    const DebugThreadView* originalViews = nullptr;
    std::thread::id workWorker;
    size_t recoveries = 0;
    size_t publications = 0;
    bool sameStop = true;
    bool result = f.controller->run_stopped([&](const std::vector<DebugThreadView>& views, std::string& error) {
        std::lock_guard lock(f.model->mutex);
        ++publications;
        originalViews = views.data();
        workWorker = std::this_thread::get_id();
        sameStop = stopped_views(*f.model, views);
        f.model->bytesSafe = false;
        error = "publication rollback is unverified";
        return DebugWorkResult::RecoveryPending;
    }, [&](const std::vector<DebugThreadView>& views, std::string& error) {
        hx::DebugMutationLock mutation(kPID, f.model.get());
        std::lock_guard lock(f.model->mutex);
        ++recoveries;
        sameStop = sameStop && !!mutation && views.data() == originalViews && stopped_views(*f.model, views) &&
                   workWorker == std::this_thread::get_id();
        if (recoveries == 1) { error = "still unsafe"; return DebugWorkResult::RecoveryPending; }
        if (recoveries == 2) { error = "Refused is not a Complete recovery proof"; return DebugWorkResult::Refused; }
        if (recoveries == 3) throw std::runtime_error("recovery fault after side effects");
        f.model->bytesSafe = true;
        return DebugWorkResult::Complete;
    }, f.error);
    auto initial = f.controller->status();
    size_t continues = f.model->count(Op::Continue);
    check(!result && initial.byteRecoveryPending && initial.eventOutstanding && initial.ownedSuspensions == 3,
          "debug-controller: unsafe bytes retain the original genuine stop and every suspension");
    for (int attempt = 0; attempt < 3; ++attempt) {
        check(!f.controller->retry(&f.error) && f.controller->status().byteRecoveryPending,
              "debug-controller: pending/refused/thrown recovery cannot release unsafe bytes");
        check(f.model->count(Op::Continue) == continues && f.model->count(Op::Detach) == 0 &&
              f.model->count(Op::Resume) == 0,
              "debug-controller: no continuation, detach or resume before byte recovery Complete");
    }
    check(f.controller->stop(&f.error) && publications == 1 && recoveries == 4 && sameStop,
          "debug-controller: only the pre-registered recovery runs, once per retry, under the same worker/stop/views");
    check(f.model->balanced() && f.model->owned_handles() == 0 && f.lease.expired(),
          "debug-controller: verified recovery releases counts, handles, reservation and strong lease");
}

void test_release_faults(const Check& check) {
    const Op cases[] = {Op::Resume, Op::Close, Op::Continue, Op::Detach, Op::ThreadWait, Op::ProcessWait};
    for (Op operation : cases) {
        Fixture f;
        std::string label = std::string("debug-controller: release ") + op_name(operation);
        check(f.reserve(), label + " fixture reserves");
        if (!f.controller) continue;
        bool publication = false;
        bool result = f.controller->run_stopped([&](const std::vector<DebugThreadView>&, std::string&) {
            publication = true;
            f.model->inject(operation);
            return DebugWorkResult::Complete;
        }, f.model->safe_recovery(), f.error);
        auto pending = f.controller->status();
        check(publication && !result && pending.pending() && pending.workerAlive && !pending.byteRecoveryPending,
              label + " makes Complete work report false when checked release remains pending");
        if (operation == Op::Resume) {
            check(!pending.attached && !pending.eventOutstanding && pending.ownedSuspensions == 1 && pending.ownedHandles == 1,
                  "debug-controller: safe release-only increment permits Continue/detach but retains exact count/handle debt");
            check(f.model->count(Op::Resume) == 3,
                  "debug-controller: release attempts every independent resume without retrying a failed increment inline");
        }
        if (operation == Op::Close) {
            check(!pending.attached && !pending.eventOutstanding && pending.ownedHandles == 1 && pending.ownedSuspensions == 0,
                  "debug-controller: one failed owned close remains after independent closes and safe detach");
        }
        if (operation == Op::Continue) {
            std::lock_guard lock(f.model->mutex);
            const auto& attempt = f.model->continuations.back();
            check(pending.eventOutstanding && attempt.status == DBG_CONTINUE && !attempt.success &&
                  attempt.event.dwThreadId == kBootstrapTID &&
                  attempt.event.u.Exception.ExceptionRecord.ExceptionAddress == reinterpret_cast<void*>(kBootstrapTrap),
                  "debug-controller: failed Continue retains the complete bootstrap event and exact status");
        }
        check(f.cleanup() && f.model->balanced() && f.model->owned_handles() == 0 && f.model->recoveryCalls == 0,
              label + " retries only release, never publication or already-safe byte recovery");
    }
}

void test_exception_identity(const Check& check) {
    Fixture f;
    {
        std::lock_guard lock(f.model->mutex);
        auto create = f.model->initial.front();
        f.model->initial.clear();
        f.model->initial.push_back(create);
        auto dll = f.model->simple_event(LOAD_DLL_DEBUG_EVENT, kFirstTID);
        dll.u.LoadDll.hFile = f.model->make_handle(Model::HandleKind::EventFile);
        dll.u.LoadDll.lpBaseOfDll = reinterpret_cast<void*>(0x180000000);
        f.model->initial.push_back(dll);
        f.model->initial.push_back(f.model->exception_event(kFirstTID, EXCEPTION_BREAKPOINT, kCodeAddress));
        f.model->initial.push_back(f.model->exception_event(kSecondTID, EXCEPTION_SINGLE_STEP, kCodeAddress + 4));
        f.model->initial.push_back(f.model->create_thread_event(kBootstrapTID, kBootstrapStart));
        f.model->initial.push_back(f.model->exception_event(kBootstrapTID, EXCEPTION_BREAKPOINT, kBootstrapTrap + 1));
        f.model->initial.push_back(f.model->exception_event(kFirstTID, EXCEPTION_BREAKPOINT, kBootstrapTrap));
        f.model->initial.push_back(f.model->exception_event(kBootstrapTID, EXCEPTION_BREAKPOINT, kBootstrapTrap, 0));
        f.model->initial.push_back(f.model->exception_event(kBootstrapTID, EXCEPTION_BREAKPOINT, kBootstrapTrap));
    }
    check(f.reserve() && f.complete(), "debug-controller: full attach event stream reaches only independently identified bootstrap");
    if (!f.controller) return;
    {
        std::lock_guard lock(f.model->mutex);
        bool forwarded = true;
        size_t owned = 0;
        for (const auto& attempt : f.model->continuations) if (attempt.event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
            const auto& exception = attempt.event.u.Exception;
            bool bootstrap = attempt.event.dwThreadId == kBootstrapTID && exception.dwFirstChance == 1 &&
                exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT &&
                exception.ExceptionRecord.ExceptionAddress == reinterpret_cast<void*>(kBootstrapTrap);
            if (bootstrap) { ++owned; forwarded = forwarded && attempt.status == DBG_CONTINUE; }
            else forwarded = forwarded && attempt.status == DBG_EXCEPTION_NOT_HANDLED;
        }
        check(forwarded && owned == 1, "debug-controller: arbitrary breakpoint/single-step/wrong-thread/second-chance traps are forwarded");
        check(f.model->moduleChanges == 0 && !f.model->wrongClose,
              "debug-controller: initial module events do not fake reload provenance or close OS-owned event handles");
    }
    check(f.model->balanced() && f.model->owned_handles() == 0,
          "debug-controller: full event stream cleans both independently owned event files");
}

void test_watch_registers(const Check& check) {
    {
        Fixture f;
        check(f.reserve(), "debug-controller: existing DR0 fixture reserves");
        if (!f.controller) return;
        {
            std::lock_guard lock(f.model->mutex);
            f.model->threads[1].context.Dr7 |= 2;
            f.model->threads[1].original = f.model->threads[1].context;
        }
        check(!f.controller->start_watch({kWatchAddress, 8, true}, f.error) && f.model->count(Op::Set) == 0,
              "debug-controller: all initial contexts preflight DR0 ownership before any arm");
        check(f.cleanup() && f.model->balanced(), "debug-controller: preexisting enabled DR0 is never overwritten during refusal/release");
    }
    {
        Fixture f;
        check(f.reserve(), "debug-controller: partial-effect arm fixture reserves");
        if (!f.controller) return;
        f.model->inject(Op::Set, 2, false, true);
        check(!f.controller->start_watch({kWatchAddress, 8, true}, f.error),
              "debug-controller: failed SetThreadContext with effects refuses Watching");
        auto pending = f.controller->status();
        check(pending.phase == DebugPhase::RecoveryPending && pending.registerRestores == 2 &&
              pending.ownedSuspensions == 3 && pending.eventOutstanding,
              "debug-controller: original registers are retained before both successful and failed arm attempts");
        check(f.model->count(Op::Resume) == 0 && !f.model->unsafeContinuation,
              "debug-controller: uncertain register state never resumes/continues the initial barrier");
        check(f.cleanup() && f.model->balanced(), "debug-controller: partial arm restores exact DR0/1/2/3/6/7 and prior suspend counts");
    }
    {
        Fixture f;
        check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, false}, f.error),
              "debug-controller: a checked read/write watch reaches Watching only after real stop/contexts/continue");
        if (!f.controller) return;
        check(f.controller->status().phase == DebugPhase::Watching && f.controller->status().ownedSuspensions == 0,
              "debug-controller: initial owned increments are all restored before Watching publication");
        f.model->inject(Op::Set, 1);
        size_t before = f.model->count(Op::Continue);
        check(!f.controller->stop(&f.error), "debug-controller: failed original DR restore is a fallible Stop");
        auto pending = f.controller->status();
        {
            std::lock_guard lock(f.model->mutex);
            size_t restored = 0;
            for (const auto& thread : f.model->threads)
                if (same_debug_registers(thread.context, thread.original)) ++restored;
            check(pending.eventOutstanding && pending.attached && pending.registerRestores == 1 && restored >= 3,
                  "debug-controller: one failed restore does not prevent independent original DR restores/owned closes");
        }
        check(f.model->count(Op::Break) == 1 && f.model->count(Op::Continue) == before + 1 && f.model->count(Op::Detach) == 0,
              "debug-controller: native-style Stop issues break and retains its verified real event while any DR restore is unsafe");
        check(f.cleanup() && f.model->balanced(), "debug-controller: retry restores only remaining original DR debt on the same affine worker");
    }
}

void test_watch_events(const Check& check) {
    Fixture f;
    check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
          "debug-controller: future-thread/hit fixture starts a genuine watch");
    if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
    size_t continues = f.model->count(Op::Continue);
    DWORD newTID = 7501;
    {
        std::lock_guard lock(f.model->mutex);
        f.model->add_thread(newTID, 3);
        f.model->queued.push_back(f.model->create_thread_event(newTID, kCodeAddress));
        f.model->cv.notify_all();
    }
    check(f.model->wait_for(Op::Continue, continues + 1), "debug-controller: future CREATE_THREAD is processed without UI pumping");
    {
        std::lock_guard lock(f.model->mutex);
        const auto& thread = f.model->threads[f.model->find_thread(newTID)];
        check(thread.context.Dr0 == kWatchAddress && (thread.context.Dr7 & 1) &&
              thread.suspensions == 3 && thread.increments == 1 && thread.decrements == 1,
              "debug-controller: a future thread is fully captured/armed before Continue and loses exactly one owned increment");
    }
    continues = f.model->count(Op::Continue);
    auto hit = f.model->exception_event(newTID, EXCEPTION_SINGLE_STEP, kCodeAddress + 0x20);
    hit.u.Exception.ExceptionRecord.NumberParameters = 2;
    hit.u.Exception.ExceptionRecord.ExceptionInformation[0] = kCodeAddress + 0x21;
    hit.u.Exception.ExceptionRecord.ExceptionInformation[1] = 0xffff0ff0 | 1 | 4;
    f.model->queue(hit);
    check(f.model->wait_for(Op::Continue, continues + 1), "debug-controller: owned DR0 write hit is captured and continued");
    auto hits = f.controller->hits();
    check(hits.size() == 1 && hits[0].tid == newTID && hits[0].rip == kCodeAddress + 0x21 &&
          hits[0].count == 1 && (hits[0].context.Dr6 & 5) == 5,
          "debug-controller: owned hit retains complete context, exact RIP/TID and count");
    {
        std::lock_guard lock(f.model->mutex);
        const auto& thread = f.model->threads[f.model->find_thread(newTID)];
        check(thread.context.Dr6 == (0xffff0ff0 | 4) &&
              f.model->continuations.back().status == DBG_EXCEPTION_NOT_HANDLED,
              "debug-controller: clearing owned DR6.B0 preserves other hit flags and forwards their exception");
    }
    continues = f.model->count(Op::Continue);
    hit.u.Exception.ExceptionRecord.ExceptionInformation[1] = 0xffff0ff0 | 2;
    f.model->queue(hit);
    check(f.model->wait_for(Op::Continue, continues + 1) && f.controller->hits().size() == 1,
          "debug-controller: a non-owned hardware single-step neither clears flags nor produces hits");
    continues = f.model->count(Op::Continue);
    hit.u.Exception.ExceptionRecord.ExceptionInformation[1] = 0xffff0ff0 | 1;
    for (size_t i = 0; i < 300; ++i) {
        hit.u.Exception.ExceptionRecord.ExceptionInformation[0] = kCodeAddress + 0x1000 + i;
        f.model->queue(hit);
    }
    check(f.model->wait_for(Op::Continue, continues + 300) && f.controller->hits().size() == 256,
          "debug-controller: hit storage remains bounded to the 256 entries reserved before attach");
    {
        auto dll = f.model->simple_event(LOAD_DLL_DEBUG_EVENT, newTID);
        {
            std::lock_guard lock(f.model->mutex);
            dll.u.LoadDll.hFile = f.model->make_handle(Model::HandleKind::EventFile);
        }
        continues = f.model->count(Op::Continue);
        f.model->queue(dll);
        f.model->queue(f.model->simple_event(UNLOAD_DLL_DEBUG_EVENT, newTID));
        check(f.model->wait_for(Op::Continue, continues + 2), "debug-controller: live load/unload events are pumped");
        std::lock_guard lock(f.model->mutex);
        check(f.model->moduleChanges == 2, "debug-controller: only post-bootstrap load/unload events invalidate module provenance");
    }
    check(f.cleanup() && f.model->balanced() && f.model->owned_handles() == 0,
          "debug-controller: watch stop restores all original flags/registers including future-thread state");
}

void test_future_thread_failure(const Check& check) {
    Fixture f;
    check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
          "debug-controller: future partial-arm fixture starts");
    if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
    f.model->inject(Op::Set, 1, false, true);
    DWORD tid = 7601;
    size_t continues = f.model->count(Op::Continue);
    {
        std::lock_guard lock(f.model->mutex);
        f.model->add_thread(tid, 1);
        f.model->queued.push_back(f.model->create_thread_event(tid, kCodeAddress));
        f.model->cv.notify_all();
    }
    check(await_status(f.controller, [](const auto& status) { return status.phase == DebugPhase::RecoveryPending; }),
          "debug-controller: future-thread Set failure cannot remain falsely Watching");
    auto pending = f.controller->status();
    check(pending.eventOutstanding && pending.ownedSuspensions == 1 && pending.registerRestores == 4 &&
          f.model->count(Op::Continue) == continues,
          "debug-controller: failed future arm retains exact creation event, original DRs and one increment");
    check(f.cleanup() && f.model->balanced() && f.model->count(Op::Break) == 1,
"debug-controller: retry restores under the existing creation barrier then verifies a post-disarm drain barrier");
}

void test_hit_failure(const Check& check) {
    for (Op fault : {Op::Get, Op::Set}) {
        Fixture f;
        check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
              "debug-controller: failed-hit fixture starts");
        if (!f.controller || f.controller->status().phase != DebugPhase::Watching) continue;
        f.model->inject(fault, 1, true, true);
        size_t continues = f.model->count(Op::Continue);
        auto event = f.model->exception_event(kFirstTID, EXCEPTION_SINGLE_STEP, kCodeAddress + 0x321);
        event.u.Exception.ExceptionRecord.NumberParameters = 2;
        event.u.Exception.ExceptionRecord.ExceptionInformation[0] = kCodeAddress + 0x322;
        event.u.Exception.ExceptionRecord.ExceptionInformation[1] = 0xffff0ff0 | 1;
        f.model->queue(event);
        check(await_status(f.controller, [](const auto& status) { return status.phase == DebugPhase::RecoveryPending; }),
              "debug-controller: failed hit context/DR6 clear retains a real event instead of remaining Watching");
        check(!f.controller->retry(&f.error) && f.controller->status().eventOutstanding &&
              f.model->count(Op::Continue) == continues,
              "debug-controller: persistent hit classification/restore failure cannot continue unsafe register state");
        f.model->repair();
        check(f.controller->retry(&f.error) && f.model->balanced() && f.controller->hits().size() == 1 &&
              f.controller->hits()[0].count == 1,
              "debug-controller: retry preserves classification evidence and captures an owned hit only once");
        {
            std::lock_guard lock(f.model->mutex);
            check(f.model->continuations.back().status == DBG_CONTINUE,
                  "debug-controller: a retried proven owned single-step keeps its exact owned continuation status");
        }
    }
}

void test_thread_identity_reuse(const Check& check) {
    {
        Fixture f;
        check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
              "debug-controller: duplicate live-TID fixture starts");
        if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
        DEBUG_EVENT duplicate{};
        {
            std::lock_guard lock(f.model->mutex);
            duplicate = f.model->create_thread_event(kSecondTID, kCodeAddress);
        }
        const size_t sets = f.model->count(Op::Set);
        const size_t continued = f.model->count(Op::Continue);
        f.model->queue(duplicate);
        check(f.model->wait_for(Op::Continue, continued + 1) && f.controller->status().phase == DebugPhase::Watching &&
              f.model->count(Op::Set) == sets,
              "debug-controller: first queued CREATE_THREAD reconciles a snapshot-held live thread without rearming or recapturing originals");
        f.model->queue(duplicate);
        check(await_status(f.controller, [](const auto& status) { return status.phase == DebugPhase::RecoveryPending; }),
              "debug-controller: a second CREATE_THREAD for the same held live identity refuses without overwriting saved DR state");
        check(f.cleanup() && f.model->balanced(), "debug-controller: duplicate identity release uses only originally held handles");
    }
    {
        Fixture f;
        check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
              "debug-controller: exited/reused TID fixture starts");
        if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
        size_t continued = f.model->count(Op::Continue);
        f.model->queue(f.model->simple_event(EXIT_THREAD_DEBUG_EVENT, kSecondTID));
        check(f.model->wait_for(Op::Continue, continued + 1), "debug-controller: exact original thread exit is observed under its held handle");
        size_t replacement = 0;
        continued = f.model->count(Op::Continue);
        {
            std::lock_guard lock(f.model->mutex);
            replacement = f.model->add_thread(kSecondTID, 4);
            f.model->threads[replacement].context.Dr0 += 0x1000;
            f.model->threads[replacement].original = f.model->threads[replacement].context;
            f.model->queued.push_back(f.model->create_thread_event(kSecondTID, kCodeAddress));
            f.model->cv.notify_all();
        }
        check(f.model->wait_for(Op::Continue, continued + 1) && f.controller->status().phase == DebugPhase::Watching,
              "debug-controller: a signaled original thread permits a fresh held handle for a reused numeric TID");
        check(f.cleanup() && f.model->balanced(),
              "debug-controller: TID reuse restores the new thread's own original DR0, never the exited incarnation's registers/count");
        {
            std::lock_guard lock(f.model->mutex);
            check(f.model->threads[replacement].suspensions == 4 &&
                  same_debug_registers(f.model->threads[replacement].context, f.model->threads[replacement].original),
                  "debug-controller: reused-thread provenance preserves the replacement's four preexisting suspensions");
        }
    }
}

void test_watch_wait_failure(const Check& check) {
    Fixture f;
    check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
          "debug-controller: wait-error fixture starts");
    if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
    {
        std::lock_guard lock(f.model->mutex);
        f.model->timeoutError = WAIT_TIMEOUT;
    }
    size_t waits = f.model->count(Op::Wait);
    check(f.model->wait_for(Op::Wait, waits + 2) && f.controller->status().phase == DebugPhase::Watching,
          "debug-controller: ERROR_SEM_TIMEOUT and WAIT_TIMEOUT are the only non-fatal idle wait results");
    f.model->inject(Op::Wait, 1, false, false, ERROR_INVALID_HANDLE);
    check(await_status(f.controller, [](const auto& status) { return status.phase == DebugPhase::RecoveryPending; }),
          "debug-controller: a non-timeout watch wait error retains attachment/worker/reservation");
    check(f.controller->status().attached && !f.controller->status().eventOutstanding,
          "debug-controller: failed wait never invents an outstanding event barrier");
    check(f.cleanup() && f.model->count(Op::Break) == 2 && f.model->balanced(),
"debug-controller: wait-error retry acquires genuine pre-restore and post-disarm events on the original worker");
}

void test_queued_watch_release(const Check& check) {
    for (bool causeAlreadyVisible : {true, false}) {
    Fixture f;
    check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
          "debug-controller: queued pre-disarm hardware exceptions fixture reaches Watching");
    if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
    f.model->inject(Op::Wait, 1, true, false, ERROR_INVALID_HANDLE);
    check(await_status(f.controller, [](const auto& status) { return status.phase == DebugPhase::RecoveryPending; }),
          "debug-controller: queued exception fixture pauses the affine event pump without inventing a stop");
    f.model->repair();
    std::array<uintptr_t, 2> addresses{kCodeAddress + 0x310, kCodeAddress + 0x410};
    {
        std::lock_guard lock(f.model->mutex);
        for (size_t i = 0; i < addresses.size(); ++i) {
            auto& thread = f.model->threads[i];
            auto event = f.model->exception_event(thread.tid, EXCEPTION_SINGLE_STEP, addresses[i]);
            if (causeAlreadyVisible) {
                set_rip(thread.context, addresses[i]);
                thread.context.Dr6 |= 1;
            } else {
                event.u.Exception.ExceptionRecord.NumberParameters = 2;
                event.u.Exception.ExceptionRecord.ExceptionInformation[0] = addresses[i];
                event.u.Exception.ExceptionRecord.ExceptionInformation[1] = 0xffff0ff0 | 1;
            }
            f.model->delayedWatchEvents.push_back(event);
        }
    }
    check(f.controller->stop(&f.error), "debug-controller: Stop drains exceptions raised before full original DR restoration");
    const auto status = f.controller->status();
    check(status.phase == DebugPhase::Released && !status.watchDrainPending && status.queuedWatchEvents == 0 &&
          f.model->count(Op::Break) == 2,
"debug-controller: detach requires a verified post-disarm barrier and no retained owned watch events");
    size_t acknowledged = 0;
    {
        std::lock_guard lock(f.model->mutex);
        for (const auto& item : f.model->continuations)
            if (item.success && item.event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT &&
                item.event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP && item.status == DBG_CONTINUE)
                ++acknowledged;
    }
    const auto hits = f.controller->hits();
    check(acknowledged == 2 && hits.size() == 2 && (!causeAlreadyVisible ||
          (hits[0].context.Dr0 == kWatchAddress && hits[1].context.Dr0 == kWatchAddress)),
          "debug-controller: queued exceptions preserve known pre-restore context or classify late DR6 by historical owned-slot provenance");
    check(f.model->balanced() && f.model->owned_handles() == 0 && f.lease.expired(),
          "debug-controller: event draining preserves all prior suspensions, exact original DRs and handle balance");
    }

    Fixture failure;
    check(failure.reserve() && failure.controller->start_watch({kWatchAddress, 4, true}, failure.error),
          "debug-controller: failed post-disarm acquisition fixture reaches Watching");
    if (!failure.controller || failure.controller->status().phase != DebugPhase::Watching) return;
    failure.model->inject(Op::Break, 2, true);
    check(!failure.controller->stop(&failure.error) && failure.controller->status().watchDrainPending &&
          failure.controller->status().workerAlive && failure.controller->status().attached && failure.model->count(Op::Detach) == 0,
          "debug-controller: failed drain acquisition retains worker/reservation instead of detaching on a timeout or failed break");
    check(failure.cleanup() && !failure.controller->status().watchDrainPending && failure.model->balanced(),
          "debug-controller: drain retry never rearms a watch and releases only after a verified new event");
}

void test_process_error_context(const Check& check) {
    Fixture f;
    struct ProcessContext { std::shared_ptr<Model> model; DWORD error = ERROR_INVALID_HANDLE; };
    auto process = std::make_shared<ProcessContext>();
    process->model = f.model;
    auto binding = f.model->binding(nextSession.fetch_add(1));
    f.lease = binding.sessionOwner;
    binding.processContext = process;
    binding.wait_process = [](void* context, HANDLE handle) noexcept {
        return Model::wait_process(static_cast<ProcessContext*>(context)->model.get(), handle);
    };
    binding.process_error = [](void* context) noexcept { return static_cast<ProcessContext*>(context)->error; };
    f.controller = DebugController::reserve(std::move(binding), f.error);
    f.model->inject(Op::ProcessWait, 1, false, false, ERROR_ACCESS_DENIED);
    check(f.controller && !f.complete() && f.controller->status().errorCode == ERROR_INVALID_HANDLE && f.model->count(Op::Attach) == 0,
          "debug-controller: process-wait failure captures the matching process context error, not DebugOps error state");
    check(f.cleanup() && f.model->owned_handles() == 0 && f.lease.expired(),
          "debug-controller: distinct process/debug contexts retain fail-closed ownership and release the exact lease");
}

void test_release_only_orphan(const Check& check) {
    for (Op fault : {Op::Resume, Op::Close}) {
        Fixture f;
        check(f.reserve(), "debug-controller: release-only orphan fixture reserves");
        if (!f.controller) continue;
        check(!f.controller->run_stopped([model = f.model, fault](const auto&, std::string&) {
            std::lock_guard lock(model->mutex);
            ++model->workCalls;
            auto index = static_cast<size_t>(fault);
            model->faults[index] = Model::Fault{model->calls[index] + 1, true, false, ERROR_ACCESS_DENIED};
            return DebugWorkResult::Complete;
        }, f.model->safe_recovery(), f.error), "debug-controller: safe bytes retain fallible count/handle debt after detach");
        uint64_t id = f.controller->status().recoveryID;
        auto model = f.model;
        auto weakLease = f.lease;
        size_t before = model->count(Op::ProcessWait);
        f.controller.reset();
        check(model->wait_for(Op::ProcessWait, before + 1),
              "debug-controller: destructor dispatches a release-only retry without destroying the durable worker");
        auto orphans = hx::orphaned_debugger_recoveries();
        auto found = std::find_if(orphans.begin(), orphans.end(), [&](const auto& value) { return value.recoveryID == id; });
        check(found != orphans.end() && found->workerAlive && !found->attached && !found->eventOutstanding &&
              !found->byteRecoveryPending && found->ownedHandles != 0 && !weakLease.expired(),
              "debug-controller: orphan visibility includes safe release-only handle/count debt with its strong original lease");
        model->repair();
        check(hx::retry_orphaned_debugger_recovery(id, &f.error) && model->balanced() && weakLease.expired() &&
              model->owned_handles() == 0 && model->workCalls == 1 && model->recoveryCalls == 0,
              "debug-controller: targeted release-only orphan retry restores exact counts/closes without replaying work/recovery");
    }
}

void test_shared_reservation(const Check& check) {
    int sharedRealm = 0;
    Fixture first;
    first.realm = &sharedRealm;
    check(first.reserve(), "debug-controller: Starting reservation registers synchronously");
    if (!first.controller) return;
    Fixture reopened;
    reopened.realm = &sharedRealm;
    check(!reopened.reserve() && first.model->count(Op::Attach) == 0,
          "debug-controller: a reopened session cannot overlap an original Starting reservation in the same PID/realm");
    first.model->inject(Op::ProcessWait, 1, true);
    check(!reopened.reserve() && hx::debugger_process_reserved(kPID, &sharedRealm),
          "debug-controller: failed original held-process queries remain busy, never imply exit");
    first.model->repair();
    {
        hx::DebugMutationLock mutation(kPID, &sharedRealm);
        check(!mutation, "debug-controller: a non-owning thread cannot mutate under a Starting reservation");
    }
    first.model->recoveryAllowed = false;
    bool result = first.controller->run_stopped([model = first.model](const auto&, std::string&) {
        std::lock_guard lock(model->mutex);
        model->bytesSafe = false;
        return DebugWorkResult::RecoveryPending;
    }, first.model->safe_recovery(), first.error);
    check(!result && !reopened.reserve() && hx::debugger_process_reserved(kPID, &sharedRealm),
          "debug-controller: stopped byte-recovery ownership excludes every reopened Target/session");
    {
        std::lock_guard lock(first.model->mutex);
        first.model->exited = true;
        first.model->processWait = WAIT_OBJECT_0;
        first.model->bytesSafe = true;
        for (auto& thread : first.model->threads) thread.exited = true;
    }
    check(reopened.reserve(), "debug-controller: only exact original held-process exit permits numeric PID reuse");
    check(reopened.complete() && reopened.model->balanced(),
          "debug-controller: the new incarnation has its own lease/worker and stopped mutation admission");
    check(first.cleanup() && first.model->count(Op::Detach) == 0 && first.model->owned_handles() == 0,
          "debug-controller: old exited-owner cleanup never numerically detaches or mutates the PID's new incarnation");
    {
        hx::DebugMutationLock mutation(kPID, &sharedRealm);
        check(!!mutation, "debug-controller: released ownership admits ordinary mutation again");
    }
    check(!hx::debugger_process_reserved(kPID, &sharedRealm) && !hx::debugger_process_reserved(kPID + 1, &sharedRealm),
          "debug-controller: all shared-reservation fixture debt is removed");
}

void test_concurrent_starting(const Check& check) {
    auto model = std::make_shared<Model>();
    const void* realm = model.get();
    std::array<std::shared_ptr<DebugController>, 8> results;
    std::array<std::string, 8> errors;
    std::array<hx::DebugProcessBinding, 8> bindings;
    for (auto& binding : bindings) binding = model->binding(nextSession.fetch_add(1), realm);
    std::array<std::thread, 8> callers;
    for (size_t i = 0; i < callers.size(); ++i) callers[i] = std::thread([&, i] {
        results[i] = DebugController::reserve(std::move(bindings[i]), errors[i]);
    });
    for (auto& caller : callers) caller.join();
    size_t winners = 0;
    std::shared_ptr<DebugController> winner;
    for (auto& result : results) if (result) { ++winners; winner = result; }
    check(winners == 1 && model->count(Op::Attach) == 0,
          "debug-controller: concurrent Starting reservations linearize to one winner before attach");
    check(winner && winner->stop() && model->owned_handles() == 0,
          "debug-controller: unused reservation releases its worker/registry without any debugger-affine acquisition");
    check(!hx::debugger_process_reserved(kPID, realm), "debug-controller: concurrent reservation losers leave no registry/orphan debt");
}

void test_stopped_exclusion(const Check& check) {
    int realm = 0;
    Fixture first;
    first.realm = &realm;
    Fixture other;
    other.realm = &realm;
    check(first.reserve(), "debug-controller: concurrent stopped-work fixture reserves");
    if (!first.controller) return;
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool leave = false;
    bool result = false;
    std::thread caller([&] {
        result = first.controller->run_stopped([&](const auto&, std::string&) {
            std::unique_lock lock(mutex);
            entered = true;
            cv.notify_all();
            cv.wait(lock, [&] { return leave; });
            return DebugWorkResult::Complete;
        }, first.model->safe_recovery(), first.error);
    });
    bool stopped = false;
    {
        std::unique_lock lock(mutex);
        stopped = cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; });
    }
    check(stopped && first.controller->status().phase == DebugPhase::Stopped && !other.reserve(),
          "debug-controller: a callback executing under Stopped still excludes every concurrent reopened session");
    if (stopped) {
        hx::DebugMutationLock mutation(kPID, &realm);
        check(!mutation, "debug-controller: only the affine stopped callback worker, not its waiting caller, admits mutation");
    }
    {
        std::lock_guard lock(mutex);
        leave = true;
        cv.notify_all();
    }
    caller.join();
    check(result && first.model->balanced() && other.reserve() && other.cleanup(),
          "debug-controller: releasing a completed stopped callback admits a fresh independent reservation");
}

void test_opaque_snapshot_debt(const Check& check) {
    Fixture f;
    check(f.reserve(), "debug-controller: opaque snapshot-close fixture reserves");
    if (!f.controller) return;
    f.model->inject(Op::Close, 2);
    check(!f.complete() && f.model->workCalls == 0 && f.controller->status().ownedHandles == 2,
          "debug-controller: a failed snapshot close returns incomplete acquisition and exposes its opaque handle debt");
    f.model->inject(Op::OpaqueRelease, 1, true);
    check(!f.controller->stop(&f.error), "debug-controller: opaque helper release is fallible independently of thread/event cleanup");
    auto pending = f.controller->status();
    check(pending.ownedHandles == 1 && !pending.attached && !pending.eventOutstanding &&
          pending.workerAlive && !f.lease.expired(),
          "debug-controller: an opaque failed snapshot close survives otherwise complete continuation/detach as release-only debt");
    uint64_t id = pending.recoveryID;
    size_t before = f.model->count(Op::ProcessWait);
    f.controller.reset();
    check(f.model->wait_for(Op::ProcessWait, before + 1), "debug-controller: opaque close debt survives wrapper destruction on its original worker");
    auto orphans = hx::orphaned_debugger_recoveries();
    auto found = std::find_if(orphans.begin(), orphans.end(), [&](const auto& status) { return status.recoveryID == id; });
    check(found != orphans.end() && found->ownedHandles == 1 && found->workerAlive,
          "debug-controller: opaque helper debt is represented through callbacks, without native-context casts");
    f.model->repair();
    check(hx::retry_orphaned_debugger_recovery(id, &f.error) && f.model->owned_handles() == 0 &&
          f.model->balanced() && f.lease.expired() && f.model->workCalls == 0,
          "debug-controller: targeted retry checks the retained snapshot close and removes its own fake orphan");
}

void test_reentrant_release_deleter(const Check& check) {
    struct Owner {
        std::shared_ptr<void> lease;
        std::weak_ptr<DebugController> controller;
        bool* observed = nullptr;
        ~Owner() {
            if (auto live = controller.lock()) {
                std::string error;
                *observed = live->status().phase == DebugPhase::RecoveryPending && live->stop(&error) && error.empty();
            }
        }
    };
    auto model = std::make_shared<Model>();
    auto binding = model->binding(nextSession.fetch_add(1));
    bool observed = false;
    auto owner = std::make_shared<Owner>();
    owner->lease = std::move(binding.sessionOwner);
    owner->observed = &observed;
    binding.sessionOwner = owner;
    std::string error;
    auto controller = DebugController::reserve(std::move(binding), error);
    check(!!controller, "debug-controller: reentrant session deleter fixture reserves");
    if (!controller) return;
    owner->controller = controller;
    owner.reset();
    check(controller->run_stopped([](const auto&, std::string&) { return DebugWorkResult::Complete; },
          model->safe_recovery(), error) && observed && model->balanced(),
          "debug-controller: lease deleter can inspect/idempotently stop finalization on the worker, outside registry/state locks and before ack");
}

void test_finalization_ack(const Check& check) {
    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered = false;
        bool leave = false;
    };
    struct Owner {
        std::shared_ptr<void> lease;
        std::shared_ptr<Gate> gate;
        ~Owner() {
            std::unique_lock lock(gate->mutex);
            gate->entered = true;
            gate->cv.notify_all();
            gate->cv.wait(lock, [&] { return gate->leave; });
        }
    };
    int realm = 0;
    auto model = std::make_shared<Model>();
    auto gate = std::make_shared<Gate>();
    auto binding = model->binding(nextSession.fetch_add(1), &realm);
    std::weak_ptr<void> nativeLease = binding.sessionOwner;
    auto owner = std::make_shared<Owner>();
    owner->lease = std::move(binding.sessionOwner);
    owner->gate = gate;
    binding.sessionOwner = owner;
    std::string error;
    auto controller = DebugController::reserve(std::move(binding), error);
    check(!!controller, "debug-controller: slow finalization owner fixture reserves");
    if (!controller) {
        std::lock_guard lock(gate->mutex);
        gate->leave = true;
        return;
    }
    owner.reset();
    check(!controller->run_stopped([model](const auto&, std::string&) {
        model->inject(Op::Close, 1, true);
        return DebugWorkResult::Complete;
    }, model->safe_recovery(), error), "debug-controller: finalization fixture first retains independent close debt");
    uint64_t id = controller->status().recoveryID;
    controller.reset();
    model->repair();
    std::atomic<bool> returned{false};
    bool result = false;
    std::thread retry([&] {
        std::string localError;
        result = hx::retry_orphaned_debugger_recovery(id, &localError);
        returned.store(true, std::memory_order_release);
        gate->cv.notify_all();
    });
    bool entered = false;
    {
        std::unique_lock lock(gate->mutex);
        entered = gate->cv.wait_for(lock, std::chrono::seconds(2), [&] { return gate->entered; });
    }
    check(entered && !returned.load(std::memory_order_acquire) && !nativeLease.expired(),
          "debug-controller: targeted retry does not acknowledge Released while its strong native lease deleter is still running");
    Fixture reopened;
    reopened.realm = &realm;
    size_t waits = model->count(Op::ProcessWait);
    check(!reopened.reserve() && model->count(Op::ProcessWait) == waits,
          "debug-controller: finalizing live owner remains reserved without querying its moved-out process context");
    {
        std::lock_guard lock(gate->mutex);
        gate->leave = true;
        gate->cv.notify_all();
    }
    retry.join();
    check(result && nativeLease.expired() && model->owned_handles() == 0 && model->balanced(),
          "debug-controller: finalization drops captures outside locks before successful retry acknowledgement");
    check(hx::retry_orphaned_debugger_recovery(id, &error) && reopened.reserve() && reopened.cleanup(),
          "debug-controller: only fully finalized IDs become idempotent retired recoveries and admit a reopened process");
}

void test_orphan_lifetime(const Check& check) {
    Fixture f;
    check(f.reserve(), "debug-controller: orphan fixture reserves");
    if (!f.controller) return;
    f.model->recoveryAllowed = false;
    auto model = f.model;
    check(!f.controller->run_stopped([model](const auto&, std::string&) {
        std::lock_guard lock(model->mutex);
        ++model->workCalls;
        model->bytesSafe = false;
        return DebugWorkResult::RecoveryPending;
    }, model->safe_recovery(), f.error), "debug-controller: orphan owns unsafe byte and release debt before wrapper destruction");
    uint64_t id = f.controller->status().recoveryID;
    std::weak_ptr<void> lease = f.lease;
    auto affinity = model->debuggerWorker;
    size_t waitsBeforeDestruction = model->count(Op::ProcessWait);
    f.controller.reset();
    check(model->wait_for(Op::ProcessWait, waitsBeforeDestruction + 1),
          "debug-controller: wrapper destruction requests release without joining/discarding its worker");
    auto orphans = hx::orphaned_debugger_recoveries();
    auto found = std::find_if(orphans.begin(), orphans.end(), [&](const auto& status) { return status.recoveryID == id; });
    check(found != orphans.end() && found->workerAlive && found->byteRecoveryPending && found->eventOutstanding && !lease.expired(),
          "debug-controller: orphan registry strongly retains worker, barrier, exact process lease and recovery ID");
    check(!hx::retry_orphaned_debugger_recovery(id, &f.error),
          "debug-controller: targeted orphan recovery remains fallible while pre-registered rollback refuses");
    model->repair();
    check(hx::retry_orphaned_debugger_recovery(id, &f.error) &&
          hx::retry_orphaned_debugger_recovery(id, &f.error) && model->workCalls == 1,
          "debug-controller: explicit orphan recovery is targeted/idempotent and never replays publication");
    check(model->debuggerWorker == affinity && model->balanced() && model->owned_handles() == 0 && lease.expired(),
          "debug-controller: orphan recovery finishes on the original worker and releases exact ownership");
    orphans = hx::orphaned_debugger_recoveries();
    check(std::none_of(orphans.begin(), orphans.end(), [&](const auto& status) { return status.recoveryID == id; }) &&
          !hx::retry_orphaned_debugger_recovery(std::numeric_limits<uint64_t>::max(), &f.error),
          "debug-controller: recovered fake orphan is removed and unknown IDs do not recover unrelated owners");
}

void test_process_exit(const Check& check) {
    Fixture f;
    check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
          "debug-controller: process-exit fixture starts");
    if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
    auto event = f.model->simple_event(EXIT_PROCESS_DEBUG_EVENT, kFirstTID);
    event.u.ExitProcess.dwExitCode = 19;
    size_t continues = f.model->count(Op::Continue);
    f.model->inject(Op::Continue, 1);
    f.model->queue(event);
    check(f.model->wait_for(Op::Continue, continues + 1) && await_status(f.controller, [](const auto& status) {
        return status.phase == DebugPhase::RecoveryPending && status.errorCode == ERROR_ACCESS_DENIED;
    }),
          "debug-controller: failed process-exit continuation leaves durable recovery pending");
    auto pending = f.controller->status();
    check(pending.eventOutstanding && !pending.processExited && pending.attached,
          "debug-controller: receiving EXIT_PROCESS is not proof that the exact held process has exited");
    {
        std::lock_guard lock(f.model->mutex);
        const auto& attempt = f.model->continuations.back();
        check(attempt.event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT &&
              attempt.event.u.ExitProcess.dwExitCode == 19 && attempt.status == DBG_CONTINUE && !attempt.success,
              "debug-controller: full process-exit event/status survive failed continuation");
    }
    check(f.cleanup() && f.controller->status().processExited && f.model->owned_handles() == 0 && f.model->count(Op::Detach) == 0,
          "debug-controller: successful EXIT continuation plus exact process wait discharge remote debt, not owned close checks");
}

void test_terminal_exit_order(const Check& check) {
    {
        Fixture f;
        check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
              "debug-controller: pre-signal terminal thread fixture starts");
        if (!f.controller || f.controller->status().phase != DebugPhase::Watching) return;
        {
            std::lock_guard lock(f.model->mutex);
            f.model->signalThreadsAtTerminalWait = false;
        }
        size_t beforeSet = f.model->count(Op::Set);
        size_t continued = f.model->count(Op::Continue);
        f.model->queue(f.model->simple_event(EXIT_THREAD_DEBUG_EVENT, kSecondTID));
        check(f.model->wait_for(Op::Continue, continued + 1) &&
              await_status(f.controller, [](const auto& status) { return status.registerRestores == 2; }),
              "debug-controller: exact terminal EXIT_THREAD advances shutdown before its held wait can signal");
        check(f.model->count(Op::Set) == beforeSet && f.controller->status().phase == DebugPhase::Watching,
              "debug-controller: terminal thread context is never required or mutated after user-code execution has ended");
        check(f.cleanup() && f.model->balanced(),
              "debug-controller: held thread exit discharges only its original remote registers, with checked handle close");
    }
    for (bool failWait : {false, true}) {
        Fixture f;
        check(f.reserve() && f.controller->start_watch({kWatchAddress, 8, true}, f.error),
              "debug-controller: pre-signal terminal process fixture starts");
        if (!f.controller || f.controller->status().phase != DebugPhase::Watching) continue;
        {
            std::lock_guard lock(f.model->mutex);
            f.model->signalThreadsAtTerminalWait = false;
            f.model->signalProcessAfterExitContinue = false;
        }
        size_t beforeSet = f.model->count(Op::Set);
        f.model->queue(f.model->simple_event(EXIT_PROCESS_DEBUG_EVENT, kFirstTID));
        check(await_status(f.controller, [](const auto& status) {
            return status.phase == DebugPhase::RecoveryPending && !status.eventOutstanding && status.ownedHandles == 0;
        }), "debug-controller: terminal Continue and checked thread cleanup occur before exact process signal confirmation");
        check(!f.controller->status().processExited && f.model->count(Op::Set) == beforeSet,
              "debug-controller: receipt/continuation alone never pretend the exact held process has exited");
        if (failWait) {
            f.model->inject(Op::ProcessWait);
            check(await_status(f.controller, [](const auto& status) {
                return status.errorCode == ERROR_ACCESS_DENIED;
            }), "debug-controller: a real exit-confirmation wait error stops automatic confirmation and retains debt");
            size_t waits = f.model->count(Op::ProcessWait);
            check(!f.model->wait_for(Op::ProcessWait, waits + 1, std::chrono::milliseconds(50)),
                  "debug-controller: non-timeout exit wait failure is not polled or silently retried");
        }
        {
            std::lock_guard lock(f.model->mutex);
            f.model->exited = true;
            f.model->processWait = WAIT_OBJECT_0;
            f.model->cv.notify_all();
        }
        check((failWait ? f.controller->retry(&f.error) : await_status(f.controller, [](const auto& status) {
            return status.phase == DebugPhase::Released;
        })) && f.controller->status().processExited && f.model->count(Op::Detach) == 0 && f.model->owned_handles() == 0,
              "debug-controller: normal signal lag completes on the worker; actual query errors need explicit retry, never numeric detach");
    }
}

struct ActivityModel : std::enable_shared_from_this<ActivityModel> {
    std::mutex mutex;
    const void* realm = nullptr;
    uint64_t id = 0;
    bool processHandle = false;
    bool threadHandle = false;
    bool argument = false;
    bool threadLive = false;
    bool processExited = false;
    bool queryFails = false;
    bool threadWaitFails = false;
    bool forceTrue = false;
    bool forceFalse = false;
    bool reenter = false;
    bool protocolViolation = false;
    bool callbackOutsideRegistry = true;
    size_t acquisitions = 0;
    size_t releases = 0;
    size_t processQueries = 0;
    size_t frees = 0;
    size_t threadCloses = 0;
    size_t processCloses = 0;
    size_t failFree = 0;
    size_t failThreadClose = 0;
    size_t failProcessClose = 0;
    size_t throwRelease = 0;
    DWORD error = ERROR_SUCCESS;

    explicit ActivityModel(const void* value) : realm(value) {}

    static ActivityModel& self(void* context) { return *static_cast<ActivityModel*>(context); }

    static DWORD wait_process(void* context) noexcept {
        auto& model = self(context);
        hx::DebugMutationLock independent(kPID + 1, model.realm);
        std::lock_guard lock(model.mutex);
        model.callbackOutsideRegistry = model.callbackOutsideRegistry && !!independent;
        ++model.processQueries;
        if (model.queryFails || !model.processHandle) {
            model.error = ERROR_INVALID_HANDLE;
            return WAIT_FAILED;
        }
        return model.processExited ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }

    static bool release(void* context, std::string& text) {
        auto& model = self(context);
        {
            hx::DebugMutationLock independent(kPID + 1, model.realm);
            std::lock_guard lock(model.mutex);
            model.callbackOutsideRegistry = model.callbackOutsideRegistry && !!independent;
        }
        if (model.reenter) {
            std::string error;
            bool blocked = !hx::retry_process_activity(model.id, &error);
            std::lock_guard lock(model.mutex);
            model.protocolViolation = model.protocolViolation || !blocked || error.empty();
        }
        std::lock_guard lock(model.mutex);
        ++model.releases;
        if (model.throwRelease == model.releases) {
            model.threadHandle = false; // A checked local close happened before error reporting threw.
            throw std::runtime_error("activity cleanup fault after effects");
        }
        if (model.forceTrue) return true;
        if (model.forceFalse) { text = "controlled incomplete cleanup"; return false; }
        if (model.processExited) {
            model.threadLive = false;
            model.argument = false; // Only a held process signal discharges this remote allocation.
        } else if (model.threadLive || model.threadWaitFails) {
            model.error = model.threadWaitFails ? ERROR_INVALID_HANDLE : WAIT_TIMEOUT;
            text = "original remote thread is not confirmed complete";
            return false;
        }
        if (model.argument) {
            ++model.frees;
            if (model.failFree == model.frees) { model.error = ERROR_ACCESS_DENIED; text = "argument free failed"; }
            else model.argument = false;
        }
        if (model.threadHandle) {
            ++model.threadCloses;
            if (model.failThreadClose == model.threadCloses) { model.error = ERROR_ACCESS_DENIED; text = "thread close failed"; }
            else model.threadHandle = false;
        }
        // Keep the exact process identity until every other local/remote owner
        // has gone. A late PID reuse must never turn cleanup into a new lookup.
        if (!model.threadHandle && !model.argument && model.processHandle) {
            ++model.processCloses;
            if (model.failProcessClose == model.processCloses) { model.error = ERROR_ACCESS_DENIED; text = "process close failed"; }
            else model.processHandle = false;
        }
        return !model.processHandle && !model.threadHandle && !model.argument;
    }

    static size_t handles(void* context) noexcept {
        auto& model = self(context);
        std::lock_guard lock(model.mutex);
        return static_cast<size_t>(model.processHandle) + model.threadHandle;
    }

    static size_t allocations(void* context) noexcept {
        auto& model = self(context);
        std::lock_guard lock(model.mutex);
        return model.argument ? 1 : 0;
    }

    static DWORD last_error(void* context) noexcept {
        auto& model = self(context);
        std::lock_guard lock(model.mutex);
        return model.error;
    }

    hx::ProcessActivityBinding binding() {
        hx::ProcessActivityBinding value;
        value.owner = shared_from_this();
        value.wait_process = wait_process;
        value.release = release;
        value.owned_handles = handles;
        value.remote_allocations = allocations;
        value.last_error = last_error;
        return value;
    }

    uint64_t claim(std::string& diagnostic) {
        hx::DebugMutationLock mutation(kPID, realm);
        id = mutation.retain_activity(binding(), diagnostic);
        return id;
    }

    void acquire() {
        std::lock_guard lock(mutex);
        ++acquisitions;
        processHandle = threadHandle = argument = threadLive = true;
    }
};

void test_process_activities(const Check& check) {
    int realm = 0;
    auto model = std::make_shared<ActivityModel>(&realm);
    std::string error;
    uint64_t id = model->claim(error);
    check(id != 0 && model->acquisitions == 0 && model->processQueries == 0,
          "process-activity: Starting claims shared reservation before any native resource/thread acquisition");
    if (!id) return;
    auto rows = hx::process_activity_recoveries();
    auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return value.recoveryID == id; });
    check(row != rows.end() && row->phase == DebugPhase::Starting && !row->countsKnown,
          "process-activity: Starting metadata is visible without racing mutable initial producer fields");
    check(!hx::retry_process_activity(id, &error) && model->releases == 0 && model->processQueries == 0,
          "process-activity: retry refuses Starting rather than invoking cleanup or liveness callbacks before producer completion");
    Fixture debugger;
    debugger.realm = &realm;
    check(!debugger.reserve() && hx::debugger_process_reserved(kPID, &realm),
          "process-activity: Starting excludes every reopened controller in the same numeric PID/realm");
    {
        hx::DebugMutationLock mutation(kPID, &realm);
        check(!mutation, "process-activity: ordinary Target-mediated mutation cannot overlap raw activity acquisition");
    }
    model->acquire();
    check(!hx::complete_process_activity(id, &error) && model->frees == 0 && model->threadCloses == 0 && model->argument,
          "process-activity: unconfirmed remote thread completion never frees its live argument or closes its owned identity");
    rows = hx::process_activity_recoveries();
    row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return value.recoveryID == id; });
    check(row != rows.end() && row->phase == DebugPhase::RecoveryPending && row->countsKnown &&
          row->ownedHandles == 2 && row->remoteAllocations == 1,
          "process-activity: pending thread/argument/process ownership is cached and visible after the producer ends");
    std::weak_ptr<ActivityModel> weak = model;
    model.reset();
    check(!weak.expired(), "process-activity: intrusive registry retains its opaque owner after the producer wrapper disappears");
    model = weak.lock();
    model->queryFails = true;
    check(!debugger.reserve(), "process-activity: failed exact process liveness query remains busy, never implies exit");
    model->queryFails = false;
    model->threadWaitFails = true;
    check(!hx::retry_process_activity(id, &error) && model->argument && model->frees == 0,
          "process-activity: failed held-thread wait retains arguments and never replays native work");
    model->threadWaitFails = false;
    model->threadLive = false;
    model->failFree = 1;
    model->failThreadClose = 1;
    check(!hx::retry_process_activity(id, &error) && model->frees == 1 && model->threadCloses == 1 && model->processCloses == 0,
          "process-activity: independent argument free/thread close both run, failed records keep the original process pinned");
    model->failFree = model->failThreadClose = 0;
    model->failProcessClose = 1;
    check(!hx::retry_process_activity(id, &error) && !model->argument && !model->threadHandle && model->processHandle,
          "process-activity: checked process-close failure remains release-only reservation debt");
    model->failProcessClose = 0;
    check(hx::retry_process_activity(id, &error) && hx::retry_process_activity(id, &error) &&
          hx::complete_process_activity(id, &error) && model->acquisitions == 1 && model->callbackOutsideRegistry,
          "process-activity: targeted cleanup is idempotent, outside registry locks, and never replays acquisition/publication");
    model.reset();
    check(weak.expired() && debugger.reserve() && debugger.cleanup(),
          "process-activity: only checked complete release drops its strong owner and admits a reopened debugger");
    check(!hx::retry_process_activity(1, &error) && !hx::retry_process_activity(std::numeric_limits<uint64_t>::max(), &error),
          "process-activity: debugger/unknown IDs cannot accidentally target or retire an unrelated activity");
}

void test_activity_exit_and_exceptions(const Check& check) {
    {
        int realm = 0;
        auto model = std::make_shared<ActivityModel>(&realm);
        std::string error;
        uint64_t id = model->claim(error);
        check(id != 0, "process-activity: exited-owner fixture claims");
        if (!id) return;
        model->acquire();
        model->threadLive = false;
        model->failThreadClose = 1;
        check(!hx::complete_process_activity(id, &error) && model->processHandle,
              "process-activity: local close debt retains the original held process identity");
        Fixture replacement;
        replacement.realm = &realm;
        check(!replacement.reserve(), "process-activity: a live original owner still excludes numeric PID reuse");
        model->processExited = true;
        check(replacement.reserve() && replacement.complete(),
              "process-activity: only confirmed exact original process exit allows a new incarnation's debugger/mutation admission");
        check(hx::retry_process_activity(id, &error) && model->acquisitions == 1 && model->callbackOutsideRegistry &&
              !model->processHandle && !model->threadHandle && !model->argument,
              "process-activity: exited-owner cleanup closes old handles without looking up/replaying work in the new PID incarnation");
    }
    {
        int realm = 0;
        auto model = std::make_shared<ActivityModel>(&realm);
        std::string error;
        uint64_t id = model->claim(error);
        check(id != 0, "process-activity: thrown cleanup fixture claims");
        if (!id) return;
        model->acquire();
        model->threadLive = false;
        model->throwRelease = 1;
        check(!hx::complete_process_activity(id, &error) && model->processHandle && model->argument && !model->threadHandle,
              "process-activity: thrown cleanup after effects retains every remaining original obligation");
        check(hx::retry_process_activity(id, &error) && model->acquisitions == 1,
              "process-activity: thrown cleanup retries only release, never the original native work");
    }
    {
        int realm = 0;
        auto model = std::make_shared<ActivityModel>(&realm);
        std::string error;
        uint64_t id = model->claim(error);
        check(id != 0, "process-activity: false ownership proof fixture claims");
        if (!id) return;
        model->acquire();
        model->forceTrue = true;
        check(!hx::complete_process_activity(id, &error),
              "process-activity: a callback true result cannot discard nonzero handle/allocation ownership");
        model->forceTrue = false;
        model->threadLive = false;
        model->reenter = true;
        check(hx::retry_process_activity(id, &error) && !model->protocolViolation,
              "process-activity: recursive cleanup command refuses without deadlock while outer checked release completes");
    }
    {
        Fixture f;
        auto model = std::make_shared<ActivityModel>(f.model.get());
        check(f.reserve(), "process-activity: own stopped-worker exclusion fixture reserves debugger");
        if (!f.controller) return;
        bool rejected = false;
        check(f.controller->run_stopped([&](const auto&, std::string&) {
            std::string error;
            rejected = model->claim(error) == 0 && !error.empty();
            return DebugWorkResult::Complete;
        }, f.model->safe_recovery(), f.error) && rejected && model->acquisitions == 0,
              "process-activity: even an admitted stopped worker cannot start raw remote execution under its debugger barrier");
    }
}

void test_activity_concurrency_and_deleters(const Check& check) {
    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered = false;
        bool leave = false;
    };
    struct SlowOwner {
        std::shared_ptr<ActivityModel> model;
        std::shared_ptr<Gate> gate;
    };
    int realm = 0;
    auto model = std::make_shared<ActivityModel>(&realm);
    auto gate = std::make_shared<Gate>();
    auto slow = std::make_shared<SlowOwner>();
    slow->model = model;
    slow->gate = gate;
    hx::ProcessActivityBinding binding;
    binding.owner = slow;
    binding.wait_process = [](void* context) noexcept { return ActivityModel::wait_process(static_cast<SlowOwner*>(context)->model.get()); };
    binding.release = [](void* context, std::string& error) {
        auto& owner = *static_cast<SlowOwner*>(context);
        {
            std::unique_lock lock(owner.gate->mutex);
            owner.gate->entered = true;
            owner.gate->cv.notify_all();
            owner.gate->cv.wait(lock, [&] { return owner.gate->leave; });
        }
        return ActivityModel::release(owner.model.get(), error);
    };
    binding.owned_handles = [](void* context) noexcept { return ActivityModel::handles(static_cast<SlowOwner*>(context)->model.get()); };
    binding.remote_allocations = [](void* context) noexcept { return ActivityModel::allocations(static_cast<SlowOwner*>(context)->model.get()); };
    binding.last_error = [](void* context) noexcept { return ActivityModel::last_error(static_cast<SlowOwner*>(context)->model.get()); };
    std::string error;
    uint64_t id = 0;
    {
        hx::DebugMutationLock mutation(kPID, &realm);
        id = mutation.retain_activity(std::move(binding), error);
    }
    check(id != 0, "process-activity: serialized cleanup fixture claims before acquisition");
    if (!id) return;
    model->acquire();
    model->threadLive = false;
    bool first = false, second = false;
    std::thread producer([&] { first = hx::complete_process_activity(id); });
    bool entered = false;
    {
        std::unique_lock lock(gate->mutex);
        entered = gate->cv.wait_for(lock, std::chrono::seconds(2), [&] { return gate->entered; });
    }
    Fixture debugger;
    debugger.realm = &realm;
    size_t queries = model->processQueries;
    check(entered && !debugger.reserve() && model->processQueries == queries,
          "process-activity: a cleanup in flight is conservatively busy without waiting or querying mutable owner fields");
    {
        hx::DebugMutationLock independent(kPID + 1, &realm);
        check(!!independent, "process-activity: another PID can mutate while cleanup waits outside the shared registry");
    }
    std::thread retry([&] { second = hx::retry_process_activity(id); });
    {
        std::lock_guard lock(gate->mutex);
        gate->leave = true;
        gate->cv.notify_all();
    }
    producer.join();
    retry.join();
    check(first && second && model->releases == 1 && model->acquisitions == 1 && model->callbackOutsideRegistry,
          "process-activity: concurrent completion/retry serialize one release and acknowledge retired ownership idempotently");

    struct ReentrantOwner {
        std::shared_ptr<ActivityModel> model;
        const void* realm = nullptr;
        uint64_t id = 0;
        bool* observed = nullptr;
        ~ReentrantOwner() {
            bool unlocked = false;
            { hx::DebugMutationLock independent(kPID + 1, realm); unlocked = !!independent; }
            std::string error;
            *observed = unlocked && hx::retry_process_activity(id, &error) && error.empty();
        }
    };
    bool observed = false;
    auto reentrant = std::make_shared<ReentrantOwner>();
    reentrant->model = std::make_shared<ActivityModel>(&realm);
    reentrant->realm = &realm;
    reentrant->observed = &observed;
    auto reentrantModel = reentrant->model;
    hx::ProcessActivityBinding nested;
    nested.owner = reentrant;
    nested.wait_process = [](void* context) noexcept { return ActivityModel::wait_process(static_cast<ReentrantOwner*>(context)->model.get()); };
    nested.release = [](void* context, std::string& error) { return ActivityModel::release(static_cast<ReentrantOwner*>(context)->model.get(), error); };
    nested.owned_handles = [](void* context) noexcept { return ActivityModel::handles(static_cast<ReentrantOwner*>(context)->model.get()); };
    nested.remote_allocations = [](void* context) noexcept { return ActivityModel::allocations(static_cast<ReentrantOwner*>(context)->model.get()); };
    {
        hx::DebugMutationLock mutation(kPID, &realm);
        reentrant->id = mutation.retain_activity(std::move(nested), error);
    }
    uint64_t nestedID = reentrant->id;
    check(nestedID != 0, "process-activity: reentrant finalization fixture claims");
    if (nestedID) {
        reentrantModel->acquire();
        reentrantModel->threadLive = false;
        reentrant.reset();
        check(hx::complete_process_activity(nestedID, &error) && observed,
              "process-activity: opaque owner destructor runs outside all ledger/operation locks and may idempotently retry its own finalization");
    }

    struct FailedOwner {
        const void* realm = nullptr;
        bool* observed = nullptr;
        ~FailedOwner() { hx::DebugMutationLock independent(kPID + 1, realm); *observed = !!independent; }
    };
    bool failureUnlocked = false;
    auto failed = std::make_shared<FailedOwner>();
    failed->realm = &realm;
    failed->observed = &failureUnlocked;
    hx::ProcessActivityBinding invalid;
    invalid.owner = failed;
    invalid.wait_process = [](void*) noexcept -> DWORD { return WAIT_TIMEOUT; };
    failed.reset();
    {
        hx::DebugMutationLock mutation(kPID, &realm);
        check(mutation.retain_activity(std::move(invalid), error) == 0 && failureUnlocked && !mutation,
              "process-activity: rejected binding drops the guard before its last opaque owner deleter runs");
    }
}

} // namespace

void run_debug_controller_regressions(const Check& check) {
    {
        auto native = hx::DebugOps::win32();
        check(native.native && native.context && native.attach && native.detach && native.kill_on_exit && native.break_process &&
              native.wait_event && native.continue_event && native.snapshot_threads && native.open_thread && native.thread_pid &&
              native.thread_id && native.wait_thread && native.suspend_thread && native.resume_thread && native.get_context &&
              native.set_context && native.close_handle && native.last_error && native.owned_handles && native.release_owned_handles,
              "debug-controller: native table binds every raw, fallible debugger/thread operation");
    }
    {
        std::string error;
        check(!DebugController::reserve({}, error) && !error.empty(),
              "debug-controller: incomplete binding is refused before allocating/acquiring a debugger");
        Fixture f;
        check(f.reserve() && f.controller->status().phase == DebugPhase::Starting && f.model->count(Op::Attach) == 0,
              "debug-controller: reserve creates durable storage/worker and synchronous exclusive Starting ownership");
        if (f.controller) {
            bool callbackProof = false;
            bool mutationProof = false;
            bool result = f.controller->run_stopped([&](const auto& views, std::string&) {
                hx::DebugMutationLock mutation(kPID, f.model.get());
                mutationProof = !!mutation;
                std::lock_guard lock(f.model->mutex);
                ++f.model->workCalls;
                callbackProof = stopped_views(*f.model, views);
                return DebugWorkResult::Complete;
            }, f.model->safe_recovery(), f.error);
            check(result && callbackProof && mutationProof && f.model->count(Op::Snapshot) == 2,
                  "debug-controller: work sees every FULL/debug context under a reconciled genuine barrier on the admitted worker");
            auto status = f.controller->status();
            check(status.phase == DebugPhase::Released && !status.attached && !status.eventOutstanding &&
                  !status.workerAlive && status.ownedSuspensions == 0 && status.ownedHandles == 0 &&
                  status.workerThreadID != 0 && status.sessionID != 0 && f.lease.expired(),
                  "debug-controller: successful stopped work releases worker/reservation/strong lease only after checked cleanup");
            check(f.model->balanced() && f.model->owned_handles() == 0 && !f.model->killOnExit,
                  "debug-controller: already-suspended external-model threads preserve all original counts/registers and kill-on-exit is disabled");
            check(f.controller->stop(&f.error) && f.controller->retry(&f.error),
                  "debug-controller: released controller stop/retry are idempotent");
        }
    }
    {
        const hx::DebugWatchSpec invalid[] = {
            {0, 4, true}, {kWatchAddress + 1, 4, true}, {kWatchAddress, 3, true},
            {std::numeric_limits<uintptr_t>::max() - 7, 8, true}
        };
        for (const auto& spec : invalid) {
            Fixture f;
            check(f.reserve(), "debug-controller: invalid watch specification fixture reserves");
            if (!f.controller) continue;
            check(!f.controller->start_watch(spec, f.error) && f.model->count(Op::Attach) == 0 &&
                  f.controller->status().phase == DebugPhase::Released,
                  "debug-controller: null/unaligned/unsupported/overflowing watch specs refuse before attach");
        }
    }
    {
        auto model = std::make_shared<Model>();
        auto binding = model->binding(nextSession.fetch_add(1));
        auto incomplete = std::make_shared<hx::DebugOps>(*binding.ops);
        incomplete->release_owned_handles = nullptr;
        binding.ops = incomplete;
        std::string error;
        check(!DebugController::reserve(std::move(binding), error) && model->count(Op::Attach) == 0,
              "debug-controller: opaque handle ownership without checked release is refused before acquisition");
    }
    {
        auto model = std::make_shared<Model>();
        auto binding = model->binding(nextSession.fetch_add(1));
        binding.sessionOwner = std::shared_ptr<void>(std::shared_ptr<void>{}, model.get());
        std::string error;
        check(!DebugController::reserve(std::move(binding), error) && model->count(Op::Attach) == 0,
              "debug-controller: a non-owning alias is not accepted as a strong held-process lease");
    }
    {
        auto model = std::make_shared<Model>();
        auto binding = model->binding(nextSession.fetch_add(1));
        binding.sessionOwner = std::shared_ptr<void>(binding.sessionOwner, nullptr);
        std::string error;
        auto controller = DebugController::reserve(std::move(binding), error);
        check(controller && controller->run_stopped([](const auto&, std::string&) { return DebugWorkResult::Complete; },
              model->safe_recovery(), error) && model->balanced(),
              "debug-controller: an opaque null alias with a real strong control block still pins the exact process owner");
    }
    {
        Fixture f;
        check(f.reserve(), "debug-controller: missing pre-registration fixture reserves");
        if (f.controller) {
            check(!f.controller->run_stopped([](const auto&, std::string&) { return DebugWorkResult::Complete; }, {}, f.error) &&
                  f.model->count(Op::Attach) == 0 && f.controller->status().phase == DebugPhase::Released,
                  "debug-controller: missing durable recovery is refused before attach even for apparently harmless work");
        }
    }
    {
        Fixture f;
        check(f.reserve(), "debug-controller: Refused fixture reserves");
        if (f.controller) {
            check(!f.controller->run_stopped([](const auto&, std::string& error) {
                error = "controlled admission refusal"; return DebugWorkResult::Refused;
            }, f.model->safe_recovery(), f.error) && f.controller->status().phase == DebugPhase::Released &&
                  f.error == "controlled admission refusal" && f.model->recoveryCalls == 0 && f.model->balanced(),
                  "debug-controller: Refused proves resumable bytes, releases safely and returns false without rollback replay");
        }
    }
    {
        Fixture f;
        check(f.reserve(), "debug-controller: throwing-work fixture reserves");
        if (f.controller) {
            check(!f.controller->run_stopped([model = f.model](const auto&, std::string&) -> DebugWorkResult {
                std::lock_guard lock(model->mutex);
                ++model->workCalls;
                model->bytesSafe = false;
                throw std::runtime_error("work fault after byte effects");
            }, f.model->safe_recovery(), f.error) && f.controller->status().byteRecoveryPending,
                  "debug-controller: thrown publication retains the stop and pre-registered recovery");
            check(f.cleanup() && f.model->workCalls == 1 && f.model->recoveryCalls == 1 && f.model->balanced(),
                  "debug-controller: thrown work is never replayed during verified rollback/release");
        }
    }
    test_acquisition_faults(check);
    test_snapshot_refusals(check);
    test_byte_recovery(check);
    test_release_faults(check);
    test_exception_identity(check);
    test_watch_registers(check);
    test_watch_events(check);
    test_future_thread_failure(check);
    test_hit_failure(check);
    test_thread_identity_reuse(check);
    test_watch_wait_failure(check);
    test_queued_watch_release(check);
    test_process_error_context(check);
    test_shared_reservation(check);
    test_concurrent_starting(check);
    test_stopped_exclusion(check);
    test_orphan_lifetime(check);
    test_release_only_orphan(check);
    test_opaque_snapshot_debt(check);
    test_reentrant_release_deleter(check);
    test_finalization_ack(check);
    test_process_exit(check);
    test_terminal_exit_order(check);
    test_process_activities(check);
    test_activity_exit_and_exceptions(check);
    test_activity_concurrency_and_deleters(check);
}

void test_debug_controller(const Check& check) { run_debug_controller_regressions(check); }

#ifdef HX_CONTROLLER_TEST_MAIN
#include <cstdio>
int main() {
    size_t checks = 0, failed = 0;
    test_debug_controller([&](bool okay, const std::string& text) {
        ++checks;
        if (!okay) { ++failed; std::printf("[FAIL] %s\n", text.c_str()); }
    });
    std::printf("%zu controller checks, %zu failed\n", checks, failed);
    return failed ? 1 : 0;
}
#endif
