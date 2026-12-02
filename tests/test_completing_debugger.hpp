#pragma once

// A deterministic, *completing* DebugOps model for tests that need a real
// DebugController barrier without a live child process. Unlike RefusingDebugger
// it actually attaches, publishes the CREATE_PROCESS/CREATE_THREAD/bootstrap
// breakpoint stream, opens/suspends/captures threads, continues, and detaches.
//
// Scope: publication and lifetime tests only. It deliberately does not model
// watch hits, register arming, drain, or fault injection; test_debug_controller
// keeps its own full model for those. Break_process accepts an arbitrary
// non-null process handle because the caller's process lease belongs to the
// memory model, not to this debugger model.

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "../tool/debug_controller.hpp"

namespace hx::test {

class CompletingDebugger : public std::enable_shared_from_this<CompletingDebugger> {
public:
    CompletingDebugger(DWORD pid, uintptr_t bootstrapStart, uintptr_t bootstrapTrap,
                       uintptr_t instructionAddress, std::vector<DWORD> tids = {8100, 8101, 8102})
        : pid_(pid), bootstrapStart_(bootstrapStart), bootstrapTrap_(bootstrapTrap) {
        instruction_address_ = instructionAddress;
        threads_.reserve(8);
        handles_.reserve(64);
        queued_.reserve(32);
        for (DWORD tid : tids) add_thread(tid);
        reset_events();
    }

    std::shared_ptr<const hx::DebugOps> operations() {
        auto table = std::make_shared<hx::DebugOps>();
        table->context = shared_from_this();
        table->attach = attach;
        table->detach = detach;
        table->kill_on_exit = kill_on_exit;
        table->break_process = break_process;
        table->wait_event = wait_event;
        table->continue_event = continue_event;
        table->snapshot_threads = snapshot_threads;
        table->open_thread = open_thread;
        table->thread_pid = thread_pid;
        table->thread_id = thread_id;
        table->wait_thread = wait_thread;
        table->thread_exit_code = thread_exit_code;
        table->suspend_thread = suspend;
        table->resume_thread = resume;
        table->get_context = get_context;
        table->set_context = set_context;
        table->close_handle = close_handle;
        table->last_error = last_error;
        ops_ = table;
        return table;
    }

    bool attached() const {
        std::lock_guard lock(mutex_);
        return attached_;
    }
    bool balanced() const {
        std::lock_guard lock(mutex_);
        for (const auto& thread : threads_)
            if (!thread.exited && thread.suspensions != 0) return false;
        return !outstanding_;
    }

private:
    struct Thread {
        DWORD tid = 0;
        DWORD suspensions = 0;
        CONTEXT context{};
        bool exited = false;
        bool terminating = false;
    };
    struct Handle {
        enum class Kind { Thread, File } kind = Kind::Thread;
        size_t index = 0;
        bool open = true;
    };

    DWORD pid_ = 0;
    uintptr_t bootstrapStart_ = 0;
    uintptr_t bootstrapTrap_ = 0;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<Thread> threads_;
    std::vector<Handle> handles_;
    std::vector<DEBUG_EVENT> queued_;
    size_t queuePosition_ = 0;
    DWORD nextTid_ = 8200;
    bool attached_ = false;
    bool outstanding_ = false;
    bool exited_ = false;
    DEBUG_EVENT held_{};
    DWORD lastError_ = ERROR_SUCCESS;
    std::weak_ptr<const hx::DebugOps> ops_;

    static CompletingDebugger& self(void* context) {
        return *static_cast<CompletingDebugger*>(context);
    }

    size_t add_thread(DWORD tid) {
        Thread thread;
        thread.tid = tid;
        thread.context.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
        thread.context.Dr6 = 0xffff0ff0;
        thread.context.Dr7 = 0x400;
        thread.context.EFlags = 0x202;
#if defined(_M_X64) || defined(__x86_64__)
        thread.context.Rip = instruction_address_;
        thread.context.Rsp = 0x160000000ull + static_cast<uintptr_t>(tid) * 256;
        thread.context.Rax = tid;
#else
        thread.context.Eip = static_cast<DWORD>(instruction_address_);
        thread.context.Esp = 0x60000000u + tid * 256;
#endif
        threads_.push_back(thread);
        return threads_.size() - 1;
    }

    size_t find_thread(DWORD tid) const {
        for (size_t i = threads_.size(); i != 0; --i)
            if (threads_[i - 1].tid == tid && !threads_[i - 1].exited) return i - 1;
        return threads_.size();
    }

    HANDLE make_handle(Handle::Kind kind, size_t index) {
        handles_.push_back(Handle{kind, index, true});
        return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(0xD000 + (handles_.size() - 1) * 0x10));
    }

    Handle* valid(HANDLE value) {
        const uintptr_t raw = reinterpret_cast<uintptr_t>(value);
        if (raw < 0xD000 || (raw - 0xD000) % 0x10) return nullptr;
        const size_t index = (raw - 0xD000) / 0x10;
        if (index >= handles_.size() || !handles_[index].open) return nullptr;
        return &handles_[index];
    }

    Thread* owned_thread(HANDLE value) {
        auto* handle = valid(value);
        if (!handle || handle->kind != Handle::Kind::Thread || handle->index >= threads_.size()) return nullptr;
        return &threads_[handle->index];
    }

    DEBUG_EVENT simple(DWORD code, DWORD tid) {
        DEBUG_EVENT event{};
        event.dwDebugEventCode = code;
        event.dwProcessId = pid_;
        event.dwThreadId = tid;
        return event;
    }

    DEBUG_EVENT create_thread(DWORD tid, uintptr_t start) {
        auto event = simple(CREATE_THREAD_DEBUG_EVENT, tid);
        event.u.CreateThread.hThread = make_handle(Handle::Kind::Thread, find_thread(tid));
        event.u.CreateThread.lpStartAddress = reinterpret_cast<LPTHREAD_START_ROUTINE>(start);
        return event;
    }

    DEBUG_EVENT exception(DWORD tid, DWORD code, uintptr_t address) {
        auto event = simple(EXCEPTION_DEBUG_EVENT, tid);
        event.u.Exception.dwFirstChance = 1;
        event.u.Exception.ExceptionRecord.ExceptionCode = code;
        event.u.Exception.ExceptionRecord.ExceptionAddress = reinterpret_cast<void*>(address);
        return event;
    }

    void reset_events() {
        queued_.clear();
        queuePosition_ = 0;
        auto create = simple(CREATE_PROCESS_DEBUG_EVENT, threads_.front().tid);
        create.u.CreateProcessInfo.hFile = make_handle(Handle::Kind::File, 0);
        create.u.CreateProcessInfo.lpStartAddress =
            reinterpret_cast<LPTHREAD_START_ROUTINE>(instruction_address_);
        queued_.push_back(create);
        queued_.push_back(create_thread(threads_.back().tid, bootstrapStart_));
        queued_.push_back(exception(threads_.back().tid, EXCEPTION_BREAKPOINT, bootstrapTrap_));
    }

    // instruction_address_ is only used to seed contexts; keep it as a member so
    // add_thread is usable from the constructor.
    uintptr_t instruction_address_ = 0;

    // Fires once, just before the first successful model suspend: the instant
    // between prerequisite capture (outside the stopped work) and the stopped
    // recheck, where an external writer can change the target. Runs without the
    // model mutex and must not call back into this debugger.
    std::function<void()> onFirstSuspend_;

public:
    void set_on_first_suspend(std::function<void()> hook) {
        std::lock_guard lock(mutex_);
        onFirstSuspend_ = std::move(hook);
    }

private:
    static BOOL attach(void* context, DWORD pid) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        if (pid != d.pid_ || d.attached_ || d.exited_) { d.lastError_ = ERROR_INVALID_PARAMETER; return FALSE; }
        d.attached_ = true;
        d.outstanding_ = false;
        d.reset_events();
        return TRUE;
    }

    static BOOL detach(void* context, DWORD pid) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        if (pid != d.pid_ || !d.attached_ || d.outstanding_) { d.lastError_ = ERROR_INVALID_STATE; return FALSE; }
        d.attached_ = false;
        return TRUE;
    }

    static BOOL kill_on_exit(void* context, BOOL value) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        if (value != FALSE) { d.lastError_ = ERROR_INVALID_PARAMETER; return FALSE; }
        return TRUE;
    }

    static BOOL break_process(void* context, HANDLE process) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        if (!process || !d.attached_ || d.exited_) { d.lastError_ = ERROR_INVALID_STATE; return FALSE; }
        const DWORD tid = d.nextTid_++;
        const size_t index = d.add_thread(tid);
        d.queued_.push_back(d.create_thread(tid, d.bootstrapStart_));
        d.queued_.push_back(d.exception(tid, EXCEPTION_BREAKPOINT, d.bootstrapTrap_));
        (void)index;
        d.cv_.notify_all();
        return TRUE;
    }

    static BOOL wait_event(void* context, DEBUG_EVENT* output, DWORD timeout) noexcept {
        auto& d = self(context);
        std::unique_lock lock(d.mutex_);
        if (!d.attached_ || d.outstanding_) { d.lastError_ = ERROR_INVALID_STATE; return FALSE; }
        if (d.queuePosition_ == d.queued_.size() && timeout)
            d.cv_.wait_for(lock, std::chrono::milliseconds(timeout),
                           [&] { return d.queuePosition_ != d.queued_.size(); });
        if (d.queuePosition_ == d.queued_.size() || !output) {
            d.lastError_ = ERROR_SEM_TIMEOUT;
            return FALSE;
        }
        d.held_ = d.queued_[d.queuePosition_++];
        d.outstanding_ = true;
        if (d.held_.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) {
            for (auto& thread : d.threads_) thread.exited = true;
        }
        *output = d.held_;
        return TRUE;
    }

    static BOOL continue_event(void* context, DWORD pid, DWORD tid, DWORD) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        if (!d.outstanding_ || pid != d.held_.dwProcessId || tid != d.held_.dwThreadId) {
            d.lastError_ = ERROR_INVALID_DATA;
            return FALSE;
        }
        const bool exiting = d.held_.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT ||
                             d.held_.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT;
        if (d.held_.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) {
            for (auto& thread : d.threads_) thread.exited = true;
            d.exited_ = true;
            d.attached_ = false;
        } else if (d.held_.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT) {
            const size_t index = d.find_thread(tid);
            if (index < d.threads_.size()) d.threads_[index].exited = true;
        }
        (void)exiting;
        d.outstanding_ = false;
        d.cv_.notify_all();
        return TRUE;
    }

    static bool snapshot_threads(void* context, DWORD pid, std::vector<DWORD>& output) {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        if (pid != d.pid_ || !d.attached_ || !d.outstanding_) {
            d.lastError_ = ERROR_INVALID_STATE;
            return false;
        }
        output.clear();
        for (const auto& thread : d.threads_)
            if (!thread.exited) output.push_back(thread.tid);
        return true;
    }

    static HANDLE open_thread(void* context, DWORD tid) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        const size_t index = d.find_thread(tid);
        if (index == d.threads_.size()) { d.lastError_ = ERROR_INVALID_PARAMETER; return nullptr; }
        return d.make_handle(Handle::Kind::Thread, index);
    }

    static DWORD thread_pid(void* context, HANDLE handle) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        return d.owned_thread(handle) ? d.pid_ : 0;
    }

    static DWORD thread_id(void* context, HANDLE handle) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        auto* thread = d.owned_thread(handle);
        return thread ? thread->tid : 0;
    }

    static DWORD wait_thread(void* context, HANDLE handle) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        auto* thread = d.owned_thread(handle);
        if (!thread) { d.lastError_ = ERROR_INVALID_HANDLE; return WAIT_FAILED; }
        return thread->exited || d.exited_ ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }

    static BOOL thread_exit_code(void* context, HANDLE handle, DWORD* code) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        auto* thread = d.owned_thread(handle);
        if (!thread || !code) { d.lastError_ = ERROR_INVALID_HANDLE; return FALSE; }
        *code = thread->exited || d.exited_ ? 0 : STILL_ACTIVE;
        return TRUE;
    }

    static DWORD suspend(void* context, HANDLE handle) noexcept {
        auto& d = self(context);
        DWORD prior = 0;
        std::function<void()> hook;
        {
            std::lock_guard lock(d.mutex_);
            auto* thread = d.owned_thread(handle);
            if (!thread || thread->exited) { d.lastError_ = ERROR_INVALID_HANDLE; return DWORD(-1); }
            if (!d.outstanding_) { d.lastError_ = ERROR_INVALID_STATE; return DWORD(-1); }
            prior = thread->suspensions++;
            if (d.onFirstSuspend_) hook = std::exchange(d.onFirstSuspend_, nullptr);
        }
        if (hook) {
            try { hook(); } catch (...) {}
        }
        return prior;
    }

    static DWORD resume(void* context, HANDLE handle) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        auto* thread = d.owned_thread(handle);
        if (!thread) { d.lastError_ = ERROR_INVALID_HANDLE; return DWORD(-1); }
        if (!thread->suspensions) { d.lastError_ = ERROR_INVALID_STATE; return DWORD(-1); }
        return --thread->suspensions;
    }

    static BOOL get_context(void* context, HANDLE handle, CONTEXT* output) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        auto* thread = d.owned_thread(handle);
        if (!thread || thread->exited || !output) { d.lastError_ = ERROR_INVALID_HANDLE; return FALSE; }
        *output = thread->context;
        output->ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
        return TRUE;
    }

    static BOOL set_context(void* context, HANDLE handle, const CONTEXT* input) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        auto* thread = d.owned_thread(handle);
        if (!thread || thread->exited || !input) { d.lastError_ = ERROR_INVALID_HANDLE; return FALSE; }
        if ((input->ContextFlags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS) {
            thread->context.Dr0 = input->Dr0;
            thread->context.Dr1 = input->Dr1;
            thread->context.Dr2 = input->Dr2;
            thread->context.Dr3 = input->Dr3;
            thread->context.Dr6 = input->Dr6;
            thread->context.Dr7 = input->Dr7;
        }
        if ((input->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
            thread->context.EFlags = input->EFlags;
#if defined(_M_X64) || defined(__x86_64__)
            thread->context.Rip = input->Rip;
            thread->context.Rsp = input->Rsp;
#else
            thread->context.Eip = input->Eip;
            thread->context.Esp = input->Esp;
#endif
        }
        return TRUE;
    }

    static BOOL close_handle(void* context, HANDLE value) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        auto* handle = d.valid(value);
        if (!handle) { d.lastError_ = ERROR_INVALID_HANDLE; return FALSE; }
        handle->open = false;
        return TRUE;
    }

    static DWORD last_error(void* context) noexcept {
        auto& d = self(context);
        std::lock_guard lock(d.mutex_);
        return d.lastError_;
    }
};

} // namespace hx::test
