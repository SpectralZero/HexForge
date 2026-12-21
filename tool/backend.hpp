// backend.hpp — Hexforge native tool: external process memory + injection.
//
// Target model: operate on a target via OpenProcess + ReadProcessMemory /
// WriteProcessMemory / VirtualQueryEx (no injection needed to view/scan/edit
// memory). Injection (CreateRemoteThread + LoadLibraryW) is used only to load
// umf_runtime.dll for the advanced in-target engine features.
#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <type_traits>
#include <variant>

#include "debug_controller.hpp"

namespace hx {

struct ProcEntry {
    uint32_t pid;
    std::wstring name;
};

struct ModuleEntry {
    std::wstring name;
    uintptr_t base;
    size_t size;
    std::wstring path;
};

struct RegionEntry {
    uintptr_t base;
    size_t size;
    uint32_t protect;
    uint32_t state;
    uint32_t type;
};

enum class TargetLife { Detached, Running, Exited, QueryFailed };
enum class TargetArchitecture { Unknown, X86, X64 };

struct WriteProtectionRange {
    uintptr_t address = 0;
    size_t size = 0;
    DWORD originalProtection = 0;
    uintptr_t allocationBase = 0;
    DWORD allocationProtection = 0;
    DWORD type = 0;
    DWORD error = ERROR_SUCCESS;
};

struct WriteCleanupStatus {
    uint32_t pid = 0;
    std::vector<WriteProtectionRange> protectionRanges;
    bool cachePending = false;
    uintptr_t cacheAddress = 0;
    size_t cacheSize = 0;
    DWORD cacheError = ERROR_SUCCESS;
    std::string error;

    bool pending() const { return !protectionRanges.empty() || cachePending; }
};

enum class ExecAllocationLife { Unpublished, Published, Retired };

struct ExecAllocationStatus {
    uintptr_t addr = 0;
    size_t size = 0; // declared usable bytes
    size_t span = 0; // complete page-rounded reservation
    uint64_t sessionID = 0;
    ExecAllocationLife life = ExecAllocationLife::Unpublished;
};

// Copied into an immutable per-Target table. Fake callbacks use an owned shared
// context, which is also retained if exceptional destruction quarantines a handle.
// Memory/lifecycle callbacks must not throw; enumerate_modules may allocate.
struct TargetOps {
    std::shared_ptr<void> context;
    HANDLE (*open_process)(void*, DWORD, BOOL, DWORD) noexcept = nullptr;
    BOOL (*close_handle)(void*, HANDLE) noexcept = nullptr;
    DWORD (*wait_process)(void*, HANDLE) noexcept = nullptr; // zero-time handle wait
    DWORD (*last_error)(void*) noexcept = nullptr;
    void (*system_info)(void*, SYSTEM_INFO*) noexcept = nullptr;
    void (*native_system_info)(void*, SYSTEM_INFO*) noexcept = nullptr;
    SIZE_T (*query_memory)(void*, HANDLE, LPCVOID, MEMORY_BASIC_INFORMATION*, SIZE_T) noexcept = nullptr;
    BOOL (*protect_memory)(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD*) noexcept = nullptr;
    BOOL (*read_memory)(void*, HANDLE, LPCVOID, LPVOID, SIZE_T, SIZE_T*) noexcept = nullptr;
    BOOL (*write_memory)(void*, HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T*) noexcept = nullptr;
    BOOL (*flush_cache)(void*, HANDLE, LPCVOID, SIZE_T) noexcept = nullptr;
    LPVOID (*alloc_memory)(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD) noexcept = nullptr;
    BOOL (*free_memory)(void*, HANDLE, LPVOID, SIZE_T, DWORD) noexcept = nullptr;
    BOOL (*is_wow64)(void*, HANDLE, BOOL*) noexcept = nullptr;
    // Thread control for a safe executable write. Optional: a model without these
    // cannot perform a thread-stopped code patch and must say so, not write anyway.
    bool (*enumerate_threads)(void*, DWORD, std::vector<DWORD>&) = nullptr;
    HANDLE (*open_thread)(void*, DWORD) noexcept = nullptr;   // suspend + context rights
    DWORD (*suspend_thread)(void*, HANDLE) noexcept = nullptr;
    DWORD (*resume_thread)(void*, HANDLE) noexcept = nullptr;
    BOOL (*get_thread_context)(void*, HANDLE, CONTEXT*) noexcept = nullptr;
    BOOL (*thread_exit_code)(void*, HANDLE, DWORD*) noexcept = nullptr;
    std::vector<ModuleEntry> (*enumerate_modules)(void*, HANDLE, DWORD) = nullptr;
    // Verified admission cannot infer completeness from a legacy partial vector.
    bool (*enumerate_modules_checked)(void*, HANDLE, DWORD, std::vector<ModuleEntry>&, size_t) = nullptr;

    // Memory-only injected models do not inherit native debugger permission.
    // A model that exercises code transactions supplies its own owned table.
    std::shared_ptr<const DebugOps> debugger;

    static TargetOps win32();
};

// Copied before acquisition. The same actual injection owner and cleanup path
// use these callbacks in native operation and in isolated lifetime fault models.
struct InjectionOps {
    TargetOps target;
    HANDLE (*create_thread)(void*, HANDLE, uintptr_t, LPVOID) noexcept = nullptr;
    DWORD (*wait_thread)(void*, HANDLE, DWORD) noexcept = nullptr;
    BOOL (*thread_exit)(void*, HANDLE, DWORD*) noexcept = nullptr;
    DWORD (*file_attributes)(void*, const wchar_t*) noexcept = nullptr;
    bool (*full_path)(void*, const std::wstring&, std::wstring&) = nullptr;
    bool (*system_directory)(void*, std::wstring&) = nullptr;

    static InjectionOps win32();
};

struct OrphanTargetRecovery {
    uint64_t recoveryID = 0;
    uint32_t pid = 0;
    WriteCleanupStatus cleanup;
    std::vector<ExecAllocationStatus> execAllocations;
    std::string error; // also reports a retained clean handle after a failed close
};

// Exceptional fallback only. Normal owners must check detach before destruction.
// Retry restores permissions/flushes cache, releases unpublished allocations and
// closes handles, never replays bytes. Published code stays owned until held exit.
std::vector<OrphanTargetRecovery> orphaned_target_recoveries();
bool retry_orphaned_target_recovery(uint64_t recoveryID, std::string* error = nullptr);

namespace detail { struct TargetState; }

// A transient operation lease pins one exact held process session. Copies are
// views of the same lease, not independent close/recovery owners.
class TargetSessionPin {
public:
    TargetSessionPin() = default;
    explicit operator bool() const noexcept { return state_ != nullptr; }
    uint64_t identity() const noexcept;
    uint32_t pid() const noexcept;
    TargetLife liveness(std::string* error = nullptr) const;
    bool read(uintptr_t address, void* out, size_t size) const;
    bool write(uintptr_t address, const void* in, size_t size, bool allowExecutable = true) const;
    bool retry_write_cleanup(std::string* error = nullptr) const;
    bool query(uintptr_t address, MEMORY_BASIC_INFORMATION& out) const;
    bool modules(std::vector<ModuleEntry>& out, std::string* error = nullptr, size_t cap = 4096) const;
    std::vector<ExecAllocationStatus> exec_allocations() const;
private:
    friend class Target;
    explicit TargetSessionPin(std::shared_ptr<detail::TargetState> state) : state_(std::move(state)) {}
    std::shared_ptr<detail::TargetState> state_;
};

enum class ScanType { I8, I16, I32, I64, F32, F64 };
enum class ScanCompare { Exact, Changed, Unchanged, Increased, Decreased };
// Integer queries and history never pass through floating-point storage.
using ScanValue = std::variant<int64_t, double>;
// Normalize a staged query; reject invalid native ranges before scan publication.
bool prepare_scan_value(ScanType type, ScanValue& value);

size_t type_size(ScanType t);
const char* protect_name(uint32_t protect);

std::vector<ProcEntry> list_processes();
std::vector<uint32_t> runtime_pids();            // pids exposing \\.\pipe\umf-studio-*
bool runtime_pipe_available(uint32_t pid);       // true if \\.\pipe\umf-studio-<pid> is reachable
bool find_loaded_runtime_module(uint32_t pid, std::string& loadedName);
bool enable_debug_privilege();
bool is_elevated();
std::wstring runtime_dll_path();                 // umf_runtime.dll next to this exe
bool inject_dll(uint32_t pid, const std::wstring& dll, std::string& err);
bool inject_dll(uint32_t pid, const std::wstring& dll, std::string& err, InjectionOps ops);

// Self-test hook: runs the AVX2 scan fast path and the scalar reference over the
// same synthetic memory and requires identical results. Exposed so the tool's
// --selftest can prove the hand-written SIMD path never changes an outcome.
bool scan_paths_agree(std::string& detail);

// A static pointer path: module+module_offset -> +off0 -> +off1 ... -> target.
// Resolving: p = *(module_base + module_offset); p += off[0]; p = *p; ...
struct PtrChain {
    std::wstring module;
    size_t module_offset = 0;
    std::vector<int64_t> offsets;   // applied after each deref
};

// Why a pointer-revalidation job stopped. Callers must show this verbatim rather
// than inferring success from a result count.
enum class RevalidateReason { Complete, Cancelled, Truncated, Error };
const char* revalidate_reason_name(RevalidateReason reason) noexcept;

struct RevalidateReport {
    RevalidateReason reason = RevalidateReason::Error;
    size_t chains = 0;       // total offered
    size_t attempted = 0;    // actually resolved (prefix length for Truncated)
    size_t resolved = 0;     // of those, non-zero
    uint32_t pid = 0;
    uint64_t sessionID = 0;
    std::string error;

    // True only when `resolved` may replace the caller's results.
    bool published() const noexcept {
        return reason == RevalidateReason::Complete || reason == RevalidateReason::Truncated;
    }
    std::string status() const;
};

// A live handle to a target process for external memory access.
class Target {
public:
    Target();
    explicit Target(TargetOps ops);
    ~Target();
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;

    bool attach(uint32_t pid, std::string& err);
    // Attach using an explicit TargetOps table (e.g. static PE file mode, ADR-039).
    bool attach_custom(TargetOps ops, uint32_t pid, std::string& err);
    bool detach(std::string* error = nullptr);
    bool attached() const;
    bool is_static_pe() const noexcept;
    TargetLife liveness(std::string* error = nullptr) const;
    TargetSessionPin pin_session() const;
    bool alive() const;
    uint32_t pid() const;

    std::vector<ModuleEntry> modules() const;
    std::vector<RegionEntry> regions() const;

    bool read(uintptr_t addr, void* out, size_t n) const;
    // False can mean bytes changed and caves became published. Byte undo remains
    // the caller's responsibility; potentially published caves become immutable.
    bool write(uintptr_t addr, const void* in, size_t n) const;

    // Thread-stopped executable write. Suspends every other thread in the
    // target, proves no thread's RIP is strictly inside [addr, addr+n) unless it
    // sits exactly on one of `instructionOffsets` (a boundary where the rewritten
    // bytes are safe to execute from), performs the normal journaled write, and
    // resumes exactly the threads it suspended.
    //
    // This is the safe path for patching code that the game is actively running:
    // a raw write can be observed by a thread mid-instruction and crash it.
    // Refuses (and writes nothing) when a thread is mid-instruction, when the
    // thread set cannot be stabilised, or when the target cannot be suspended.
    bool write_code(uintptr_t addr, const void* in, size_t n,
                    const std::vector<uint32_t>& instructionOffsets,
                    std::string* error = nullptr) const;

    // True when thread control is available for write_code on this target.
    bool can_write_code() const noexcept;
    bool write_data(uintptr_t addr, const void* in, size_t n) const;
    bool retry_write_cleanup(std::string* error = nullptr) const;
    WriteCleanupStatus write_cleanup_status() const;

    // Both Find Writes and code transactions use this exact-session reservation.
    // Never wait for the debugger worker while holding Target/write/cave locks.
    std::shared_ptr<DebugController> reserve_debugger(std::string& error) const;
    DebugControllerStatus debugger_status() const;
    bool retry_debugger_cleanup(std::string* error = nullptr) const;
    bool run_stopped(DebugStoppedWork work, DebugStoppedWork recovery, std::string& error) const;

    // Code generation requires confirmed X64; a failed query is never X64.
    TargetArchitecture architecture(std::string* error = nullptr) const;

    // Allocate memory in the target. `alloc_exec` prefers a block within +-2GB
    // of `prefer` so a 5-byte E9 detour can reach it (prefer=0 = anywhere); the
    // pages are RWX for code caves. Returns 0 on failure. Every attempted write
    // outside unpublished caves conservatively publishes all held-session caves,
    // including data/pointer writes and false/zero-reported transfers.
    uintptr_t alloc_exec(uintptr_t prefer, size_t size);
    // Raw free only releases an exact, owned, unpublished allocation.
    bool free_exec(uintptr_t addr);
    // After byte undo, release unpublished code or transfer published code into
    // retired lifetime ownership. Retired code remains executable and immutable
    // until the exact held target exits; this does not prove thread quiescence.
    bool release_exec(uintptr_t addr);
    // Includes live active/retired ownership from other attachments and orphans
    // in this backend, so reopening a PID cannot bypass retained code ranges.
    std::vector<ExecAllocationStatus> exec_allocations() const;
    uintptr_t module_base(const std::wstring& name) const;

    // Scanner
    // Scanner. `cancel`/`progress` are optional: a worker thread sets *cancel
    // to stop early and reads *progress (0..1) for a progress bar.
    size_t first_scan(ScanType t, ScanValue value, bool writable_only,
                      std::atomic<bool>* cancel = nullptr,
                      std::atomic<float>* progress = nullptr);
    // Legacy floating-point callers are checked before any scan state changes.
    size_t first_scan(ScanType t, double value, bool writable_only,
                      std::atomic<bool>* cancel = nullptr,
                      std::atomic<float>* progress = nullptr);
    template<class Integer, std::enable_if_t<std::is_integral_v<Integer>, int> = 0>
    size_t first_scan(ScanType t, Integer value, bool writable_only,
                      std::atomic<bool>* cancel = nullptr,
                      std::atomic<float>* progress = nullptr) {
        static_assert(sizeof(Integer) <= sizeof(int64_t), "scan integers must fit in 64 bits");
        if constexpr (std::is_unsigned_v<Integer>)
            if (static_cast<uint64_t>(value) > static_cast<uint64_t>(INT64_MAX)) return 0;
        return first_scan(t, ScanValue{static_cast<int64_t>(value)}, writable_only, cancel, progress);
    }
    // Unknown initial value: record every slot so Next Scan (increased/decreased/
    // changed) works without knowing the number.
    // `capOverride` exists so a regression test can force the cap on a small process and prove the truncation path; 0 = product default.
    // `rangeLo`/`rangeHi` restrict the scan to one address range (0,0 = whole
    // process). Main-module-only is the honest way to get a COMPLETE unknown scan
    // on a large game, where scanning every writable page would exceed the cap.
    size_t first_scan_unknown(ScanType t, bool writable_only,
                              std::atomic<bool>* cancel = nullptr,
                              std::atomic<float>* progress = nullptr,
                              size_t capOverride = 0,
                              uintptr_t rangeLo = 0, uintptr_t rangeHi = 0);
    size_t next_scan(ScanCompare c, ScanValue value,
                     std::atomic<bool>* cancel = nullptr,
                     std::atomic<float>* progress = nullptr);
    size_t next_scan(ScanCompare c, double value,
                     std::atomic<bool>* cancel = nullptr,
                     std::atomic<float>* progress = nullptr);
    template<class Integer, std::enable_if_t<std::is_integral_v<Integer>, int> = 0>
    size_t next_scan(ScanCompare c, Integer value,
                     std::atomic<bool>* cancel = nullptr,
                     std::atomic<float>* progress = nullptr) {
        if (c != ScanCompare::Exact) return next_scan(c, ScanValue{}, cancel, progress);
        static_assert(sizeof(Integer) <= sizeof(int64_t), "scan integers must fit in 64 bits");
        if constexpr (std::is_unsigned_v<Integer>)
            if (static_cast<uint64_t>(value) > static_cast<uint64_t>(INT64_MAX)) return 0;
        return next_scan(c, ScanValue{static_cast<int64_t>(value)}, cancel, progress);
    }

    // AOB / pattern scan: find a byte pattern with wildcards. `pattern` holds the
    // bytes; `mask[i] == false` marks a wildcard (pattern[i] ignored).
    // True when the last scan stopped at its result cap rather than scanning the
    // whole readable set. A capped list must be narrowed, not trusted as complete.
    bool scan_truncated() const noexcept { return scanTruncated_.load(); }

    size_t aob_scan(const std::vector<uint8_t>& pattern, const std::vector<bool>& mask,
                    bool writable_only, std::atomic<bool>* cancel = nullptr,
                    std::atomic<float>* progress = nullptr);

    // Count matches of a pattern without touching the scan session's results.
    // Stops once `cap` hits are seen, which is what a uniqueness check needs.
    // `executable_only` restricts to code regions (signatures are code); false
    // scans every readable region. Never reserves a debugger.
    size_t pattern_match_count(const std::vector<uint8_t>& pattern,
                               const std::vector<bool>& mask,
                               size_t cap = 2, bool executable_only = true,
                               std::atomic<bool>* cancel = nullptr) const;

    // Find a single pattern match, optionally restricted to [lo, hi) (a module
    // range; 0,0 = whole address space). Returns the unique match address, or 0.
    // `countOut` receives up to `cap` matches so a caller can distinguish "none"
    // from "ambiguous" instead of guessing. Read-only; never reserves a debugger.
    uintptr_t pattern_find(const std::vector<uint8_t>& pattern,
                           const std::vector<bool>& mask,
                           uintptr_t lo = 0, uintptr_t hi = 0,
                           size_t cap = 2, bool executable_only = true,
                           size_t* countOut = nullptr,
                           std::atomic<bool>* cancel = nullptr) const;
    // Text search: find occurrences of an ASCII or UTF-16LE string.
    size_t string_scan(const std::string& needle, bool utf16, bool writable_only,
                       std::atomic<bool>* cancel = nullptr,
                       std::atomic<float>* progress = nullptr);

    // Resolve the first address matching a byte pattern, without touching the
    // scan result set (used to apply AOB code patches). 0 if not found.
    uintptr_t aob_find_first(const std::vector<uint8_t>& pattern, const std::vector<bool>& mask,
                             bool writable_only) const;

    // Locate a *code* patch site. Unlike aob_find_first this only searches
    // executable memory and requires the pattern to match exactly once, so a
    // wrong or too-generic signature can't silently resolve to some unrelated
    // address and get NOP'd (which crashes the target). Returns 0 and fills
    // `err` with the reason on failure.
    uintptr_t aob_find_code_site(const std::vector<uint8_t>& pattern,
                                 const std::vector<bool>& mask, std::string& err) const;

    // Parsed export of a loaded module (for the Modules tab / hook targets).
    struct ExportEntry {
        std::string name;
        uintptr_t addr = 0;
        uint32_t rva = 0;
        std::string forwarder;
    };
    std::vector<ExportEntry> module_exports(uintptr_t module_base) const;

    void clear_scan();
    ScanType scan_type() const;

    // Thread-safe result access (scans run on a worker thread).
    size_t result_count() const;
    std::vector<uintptr_t> results_snapshot(size_t max) const;
    // A window into the result set, so the UI can page through a big scan
    // instead of silently showing only the first few hundred hits.
    std::vector<uintptr_t> results_page(size_t offset, size_t count) const;

    // Static pointer scan: find chains of pointers (with small offsets) that
    // resolve to `target`. Depth `max_level`, per-hop offset limit
    // `max_offset`. Returns up to `max_results` chains rooted in a module.
    // Runs on a worker thread: pass `cancel`/`progress` to keep the UI alive.
    std::vector<PtrChain> pointer_scan(uintptr_t target, int max_level,
                                       int64_t max_offset, int max_results,
                                       std::atomic<bool>* cancel = nullptr,
                                       std::atomic<float>* progress = nullptr);

    // Resolve a static pointer chain to its final address (0 if it breaks).
    uintptr_t resolve_chain(const PtrChain& c) const;

    // Resolve many chains against ONE pinned session, off the UI's critical path
    // and cancellably. Semantics:
    //   - the target process is leased once, so the module map cannot change
    //     between chains, and the exact session identity is reported;
    //   - `resolved` is replaced ONLY when the job publishes (Complete or
    //     Truncated). Cancelled/Error leave the caller's previous results intact,
    //     so a stale or aborted worker can never republish;
    //   - `max_resolve` bounds the number of chains attempted (0 = no bound);
    //     exceeding it publishes the resolved prefix and reports Truncated;
    //   - identity is re-checked at the end; a session change is an Error and
    //     publishes nothing.
    RevalidateReport revalidate_chains(const std::vector<PtrChain>& chains, std::vector<uintptr_t>& resolved,
                                       size_t max_resolve = 0,
                                       std::atomic<bool>* cancel = nullptr,
                                       std::atomic<float>* progress = nullptr) const;

private:
    std::shared_ptr<detail::TargetState> session_lease() const;
    static std::vector<ModuleEntry> modules_unlocked(const detail::TargetState& state);
    static std::vector<RegionEntry> regions_unlocked(const detail::TargetState& state);
    static bool read_unlocked(const detail::TargetState& state, uintptr_t addr, void* out, size_t n);
    void clear_scan_unlocked();

    std::shared_ptr<const TargetOps> ops_;
    // Lock order: session -> state.write -> executable ownership gate -> results.
    // Leases pin a session without holding locks during scans or worker joins;
    // transitions refuse pins and retained executable ownership.
    mutable std::shared_mutex session_mtx_;
    std::shared_ptr<detail::TargetState> state_;
    ScanType stype_ = ScanType::I32;
    mutable std::mutex mtx_;
    uint64_t scan_generation_ = 0;
    // Set when a scan hit its result cap (or a worker survived an allocation
    // failure). The UI must say "capped" instead of implying it has every match.
    std::atomic<bool> scanTruncated_{false};
    std::vector<uintptr_t> results_;
    std::vector<ScanValue> last_;
};

// Parse an AOB string like "48 8B ?? C3 ?? 90" into bytes + a wildcard mask.
bool parse_aob(const std::string& text, std::vector<uint8_t>& pattern, std::vector<bool>& mask);

using WriteHit = DebugHit;

// "Find what writes/accesses this address." Becomes a debugger of the target
// (DebugActiveProcess), arms a hardware data breakpoint (DR0/DR7) on every
// thread, and records the instruction pointers that trip it. Runs on its own
// debugger-affine controller. Failed stop retains its reservation/recovery owner.
class DebugWatch {
public:
    ~DebugWatch();
    bool start(const Target& target, uintptr_t addr, int size, bool on_write, std::string& err);
    bool stop(std::string* error = nullptr);
    bool running() const;
    bool pending() const;
    std::vector<WriteHit> hits() const;
    std::string status() const;

private:
    mutable std::mutex lifecycle_mtx_;
    std::shared_ptr<DebugController> controller_;
    std::string status_;
    uint64_t cancellation_generation_ = 0;
};

} // namespace hx
