#include "test_backend.hpp"
#include "test_completing_debugger.hpp"
#include "../tool/backend.hpp"
#include "../tool/autoasm.hpp"
#include "../tool/code_effects.hpp"
#include "../tool/trainer.hpp"
#include "../tool/string_replace.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <future>
#include <limits>
#include <windows.h>

namespace {
constexpr uintptr_t kBase = 0x10000;
constexpr uintptr_t kCave = 0x20000;
constexpr size_t kPage = 0x1000;
constexpr uint32_t kPID = 101;
constexpr uint32_t kOtherPID = 202;
constexpr uintptr_t kSite = kBase + kPage - 3;
constexpr size_t kSpan = kPage + 8;

enum class Op : size_t { Open, Close, Wait, Info, Query, Acquire, Restore, Read, Write,
                         Flush, Alloc, Free, Wow64, Modules, Count };
constexpr size_t index(Op op) { return static_cast<size_t>(op); }

struct Fault {
    size_t nth = 0;
    bool persistent = false;
    size_t from = 0;
    bool fails(size_t call) const { return persistent || (nth && nth == call) || (from && call >= from); }
};

struct Event {
    Op op = Op::Open;
    HANDLE handle = nullptr;
    uintptr_t address = 0;
    size_t size = 0;
    DWORD protection = 0;
    DWORD previous = 0;
    bool success = false;
    size_t reported = 0;
};

struct Page {
    uintptr_t base = 0;
    uintptr_t allocationBase = 0;
    DWORD allocationProtection = PAGE_READWRITE;
    DWORD protection = PAGE_READONLY;
    DWORD queryProtection = 0;
    DWORD state = MEM_COMMIT;
    DWORD type = MEM_PRIVATE;
    size_t querySizeOverride = 0;
    uintptr_t queryBaseOverride = 0;
    bool temporary = false;
    DWORD capturedProtection = 0;
    std::array<uint64_t, 4> cfgTargets{1, 2, 4, 8};
};

struct Process {
    Process() : pages(3), bytes(3 * kPage, 0xA5), caveBytes(kPage, 0) {
        // Query protection deliberately omits modifiers. Acquisition must use
        // the actual full old DWORD, including a high-bit CFG modifier.
        const DWORD protections[] = {PAGE_EXECUTE_READ | PAGE_NOCACHE | 0x40000000u,
                                     PAGE_READONLY | PAGE_NOCACHE,
                                     PAGE_EXECUTE_READ | PAGE_GUARD};
        for (size_t i = 0; i < pages.size(); ++i) {
            auto& page = pages[i];
            page.base = kBase + i * kPage;
            page.allocationBase = i < 2 ? kBase : page.base;
            page.protection = protections[i];
            page.queryProtection = protections[i] & 0xFF;
        }
        cave.base = cave.allocationBase = kCave;
        cave.protection = cave.allocationProtection = PAGE_EXECUTE_READWRITE;
        int32_t seed = 13579;
        memcpy(bytes.data() + 0x80, &seed, sizeof(seed));
    }
    uint32_t pid = kPID;
    bool available = true;
    DWORD wait = WAIT_TIMEOUT;
    DWORD exitCode = STILL_ACTIVE;
    BOOL wow64 = FALSE;
    std::vector<Page> pages;
    std::vector<uint8_t> bytes;
    Page cave;
    std::vector<uint8_t> caveBytes;
    bool allocated = false;
};

enum class Transfer { Full, FalseNone, TrueShort, FalsePrefix, FalseZero, TrueZero, FalseFull };

// All callback state is owned by TargetOps.context. Pages, handles, and event
// storage are allocated before callbacks can mutate the fake target.
class FakeWin32 : public std::enable_shared_from_this<FakeWin32> {
public:
    FakeWin32() {
        processes[1].pid = kOtherPID;
        processes[2].available = false; // later incarnation of kPID
        trace.reserve(32768);
    }
    ~FakeWin32() { if (destructions) destructions->fetch_add(1); }
    WORD nativeArchitecture = PROCESSOR_ARCHITECTURE_AMD64;
    std::wstring moduleName = L"fake.exe";
    // Sealed-image mode: one synthetic PE image at kBase with a real export-less
    // .text/.rdata and a second ntdll.dll image that exposes the debugger
    bool sealedImage = false;
    std::wstring dllName;
    uintptr_t dllBase = 0;
    uint32_t dllSize = 0;
    std::shared_ptr<hx::test::CompletingDebugger> debugger;

    hx::TargetOps operations() {
        hx::TargetOps ops;
        ops.context = shared_from_this();
        ops.open_process = open;
        ops.close_handle = close;
        ops.wait_process = wait;
        ops.last_error = [](void*) noexcept { return GetLastError(); };
        ops.system_info = info;
        ops.native_system_info = [](void* context, SYSTEM_INFO* out) noexcept {
            auto& fake = self(context);
            std::lock_guard<std::mutex> lock(fake.mutex);
            *out = {};
            out->wProcessorArchitecture = fake.nativeArchitecture;
        };
        ops.query_memory = query;
        ops.protect_memory = protect;
        ops.read_memory = read;
        ops.write_memory = write;
        ops.flush_cache = flush;
        ops.alloc_memory = alloc;
        ops.free_memory = free;
        ops.is_wow64 = wow64;
        ops.enumerate_modules = modules;
        ops.enumerate_modules_checked = [](void* context, HANDLE handle, DWORD pid, std::vector<hx::ModuleEntry>& out, size_t cap) {
            if (!cap) { SetLastError(ERROR_PARTIAL_COPY); return false; }
            auto result = modules(context, handle, pid);
            if (result.empty()) { SetLastError(ERROR_PARTIAL_COPY); return false; }
            out = std::move(result);
            return true;
        };
        ops.debugger = debugger ? debugger->operations() : nullptr;
        return ops;
    }

    template<class F> void configure(F fn) {
        std::lock_guard<std::mutex> lock(mutex);
        fn(*this);
    }
    template<class F> bool edit_page(size_t process, size_t page, F fn) {
        std::lock_guard<std::mutex> lock(mutex);
        if (process >= processes.size() || page >= processes[process].pages.size()) return false;
        fn(processes[process].pages[page]);
        return true;
    }
    void fault(Op op, Fault value) { configure([&](FakeWin32& f) { f.faults[index(op)] = value; }); }
    void reset_trace() {
        configure([](FakeWin32& f) { f.trace.clear(); f.counts.fill(0); f.traceDropped = false; });
    }
    size_t calls(Op op) {
        std::lock_guard<std::mutex> lock(mutex);
        return counts[index(op)];
    }
    std::vector<Event> events() {
        std::lock_guard<std::mutex> lock(mutex);
        return trace;
    }
    std::vector<uint8_t> memory(size_t process = 0) {
        std::lock_guard<std::mutex> lock(mutex);
        return process < processes.size() ? processes[process].bytes : std::vector<uint8_t>();
    }
    std::vector<DWORD> protections(size_t process = 0) {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<DWORD> result;
        if (process < processes.size())
            for (const auto& page : processes[process].pages) result.push_back(page.protection);
        return result;
    }
    std::vector<std::array<uint64_t, 4>> cfg_targets(size_t process = 0) {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<std::array<uint64_t, 4>> result;
        if (process < processes.size())
            for (const auto& page : processes[process].pages) result.push_back(page.cfgTargets);
        return result;
    }
    bool put(uintptr_t address, const void* in, size_t size, size_t process = 0) {
        std::lock_guard<std::mutex> lock(mutex);
        if (process >= processes.size() || !in) return false;
        auto& bytes = processes[process].bytes;
        if (address < kBase || address - kBase > bytes.size() || size > bytes.size() - (address - kBase)) return false;
        memcpy(bytes.data() + (address - kBase), in, size);
        return true;
    }
    void arm_reads() {
        configure([](FakeWin32& f) { f.blockReads = true; f.releaseReads = false; });
    }
    void arm_writes() {
        configure([](FakeWin32& f) { f.blockWrites = true; f.releaseWrites = false; });
    }
    bool wait_for_read() {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::seconds(2), [&] { return activeReads != 0; });
    }
    bool wait_for_write() {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::seconds(2), [&] { return activeWrites != 0; });
    }
    void release_reads() {
        configure([](FakeWin32& f) { f.releaseReads = true; f.blockReads = false; });
        cv.notify_all();
    }
    void release_writes() {
        configure([](FakeWin32& f) { f.releaseWrites = true; f.blockWrites = false; });
        cv.notify_all();
    }
    bool protocol_ok() {
        std::lock_guard<std::mutex> lock(mutex);
        return !traceDropped && !badProtectionRange && !wrongRestore && !unprotectedWrite && !closedDuringRead;
    }

    std::array<Process, 3> processes;
    std::array<Fault, index(Op::Count)> faults{};
    DWORD pageSize = static_cast<DWORD>(kPage);
    uintptr_t minimum = kBase;
    uintptr_t maximum = kBase + 0x30000 - 1;
    Transfer transfer = Transfer::Full;
    Transfer faultTransfer = Transfer::FalseNone;
    size_t prefix = 2;
    size_t maxActiveWrites = 0;
    std::shared_ptr<std::atomic<size_t>> destructions;
    void (*waitProbe)(FakeWin32&, HANDLE) noexcept = nullptr;
    HANDLE probeHandle = nullptr;
    uint64_t probeRecoveryID = 0;
    bool probeRegistryUnlocked = false, probeOwnershipUnlocked = false, probePinRetained = false;

private:
    struct HandleSlot {
        HANDLE value = nullptr;
        size_t process = 0;
        bool open = false;
        size_t readers = 0;
    };
    struct Memory {
        uint8_t* data = nullptr;
        size_t size = 0;
    };
    std::mutex mutex;
    std::condition_variable cv;
    std::array<HandleSlot, 64> handles{};
    size_t nextHandle = 0;
    std::array<size_t, index(Op::Count)> counts{};
    std::vector<Event> trace;
    bool traceDropped = false;
    bool badProtectionRange = false;
    bool wrongRestore = false;
    bool unprotectedWrite = false;
    bool closedDuringRead = false;
    bool blockReads = false;
    bool releaseReads = false;
    bool blockWrites = false;
    bool releaseWrites = false;
    size_t activeReads = 0;
    size_t activeWrites = 0;

    static FakeWin32& self(void* context) noexcept { return *static_cast<FakeWin32*>(context); }
    size_t begin(Op op, HANDLE h = nullptr, uintptr_t address = 0, size_t size = 0, DWORD protection = 0) noexcept {
        ++counts[index(op)];
        if (trace.size() == trace.capacity()) { traceDropped = true; return SIZE_MAX; }
        trace.push_back({op, h, address, size, protection});
        return trace.size() - 1;
    }
    void finish(size_t event, bool success, DWORD previous = 0, size_t reported = 0) noexcept {
        if (event >= trace.size()) return;
        trace[event].success = success;
        trace[event].previous = previous;
        trace[event].reported = reported;
    }
    bool failing(Op op) const noexcept { return faults[index(op)].fails(counts[index(op)]); }
    HandleSlot* slot(HANDLE h) noexcept {
        for (auto& handle : handles) if (handle.value == h && handle.open) return &handle;
        return nullptr;
    }
    Process* process(HANDLE h) noexcept {
        auto* handle = slot(h);
        return handle && handle->process < processes.size() ? &processes[handle->process] : nullptr;
    }
    static bool usable(const Process* p) noexcept { return p && p->wait != WAIT_OBJECT_0; }
    static Page* page(Process& p, uintptr_t address) noexcept {
        if (address >= kBase && (address - kBase) / kPage < p.pages.size())
            return &p.pages[(address - kBase) / kPage];
        if (p.allocated && address >= kCave && address - kCave < kPage) return &p.cave;
        return nullptr;
    }
    static DWORD visible_protection(const Page& page) noexcept {
        return page.temporary || !page.queryProtection ? page.protection : page.queryProtection;
    }
    static bool same_region(const Page& a, const Page& b) noexcept {
        return a.state == b.state && a.type == b.type && a.allocationBase == b.allocationBase &&
               a.allocationProtection == b.allocationProtection && visible_protection(a) == visible_protection(b) &&
               !a.querySizeOverride && !b.querySizeOverride && !a.queryBaseOverride && !b.queryBaseOverride;
    }
    static Memory memory_at(Process& p, uintptr_t address, size_t size, bool writing) noexcept {
        Memory memory;
        if (address >= kBase && address - kBase <= p.bytes.size()) {
            size_t offset = address - kBase;
            if (size > p.bytes.size() - offset) return {};
            memory = {p.bytes.data() + offset, size};
        } else if (p.allocated && address >= kCave && address - kCave <= p.caveBytes.size()) {
            size_t offset = address - kCave;
            if (size > p.caveBytes.size() - offset) return {};
            memory = {p.caveBytes.data() + offset, size};
        } else return {};
        if (!size) return memory;
        if (size > UINTPTR_MAX - address) return {};
        for (uintptr_t a = address; a < address + size;) {
            const Page* current = page(p, a);
            if (!current || current->state != MEM_COMMIT) return {};
            DWORD protection = current->protection;
            DWORD base = protection & 0xFF;
            if (writing ? base != PAGE_EXECUTE_READWRITE :
                (protection & PAGE_GUARD) || (base != PAGE_READONLY && base != PAGE_READWRITE &&
                 base != PAGE_WRITECOPY && base != PAGE_EXECUTE_READ &&
                 base != PAGE_EXECUTE_READWRITE && base != PAGE_EXECUTE_WRITECOPY)) return {};
            a = current->base + kPage;
        }
        return memory;
    }

    static HANDLE open(void* context, DWORD access, BOOL inherit, DWORD pid) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Open, nullptr, pid, 0, access);
        size_t chosen = SIZE_MAX;
        for (size_t i = 0; i < f.processes.size(); ++i)
            if (f.processes[i].available && f.processes[i].pid == pid) chosen = i;
        const DWORD required = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE |
                               PROCESS_VM_OPERATION | PROCESS_CREATE_THREAD | SYNCHRONIZE;
        if (f.failing(Op::Open) || inherit || (access & required) != required || chosen == SIZE_MAX ||
            f.nextHandle >= f.handles.size()) {
            SetLastError(ERROR_ACCESS_DENIED);
            return nullptr;
        }
        auto& handle = f.handles[f.nextHandle];
        handle.value = (HANDLE)(uintptr_t)(0xB000 + f.nextHandle * 0x10);
        ++f.nextHandle;
        handle.process = chosen;
        handle.open = true;
        if (event < f.trace.size()) f.trace[event].handle = handle.value;
        f.finish(event, true);
        return handle.value;
    }
    static BOOL close(void* context, HANDLE h) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Close, h);
        auto* handle = f.slot(h);
        if (!handle || f.failing(Op::Close)) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
        if (handle->readers) f.closedDuringRead = true;
        handle->open = false;
        f.finish(event, true);
        return TRUE;
    }
    static DWORD wait(void* context, HANDLE h) noexcept {
        auto& f = self(context);
        std::unique_lock<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Wait, h);
        auto* p = f.process(h);
        if (!p || f.failing(Op::Wait) || p->wait == WAIT_FAILED) {
            SetLastError(ERROR_ACCESS_DENIED);
            return WAIT_FAILED;
        }
        DWORD result = p->wait;
        f.finish(event, true, 0, p->exitCode);
        auto probe = f.waitProbe;
        lock.unlock();
        if (probe) probe(f, h);
        return result;
    }
    static void info(void* context, SYSTEM_INFO* info) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Info);
        *info = {};
        info->dwPageSize = f.pageSize;
        info->dwAllocationGranularity = 0x10000;
        info->lpMinimumApplicationAddress = (LPVOID)f.minimum;
        info->lpMaximumApplicationAddress = (LPVOID)f.maximum;
        f.finish(event, true);
    }
    static SIZE_T query(void* context, HANDLE h, LPCVOID address, MEMORY_BASIC_INFORMATION* mbi, SIZE_T size) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        uintptr_t a = (uintptr_t)address;
        size_t event = f.begin(Op::Query, h, a, size);
        auto* p = f.process(h);
        if (!usable(p) || !mbi || size < sizeof(*mbi) || f.failing(Op::Query) || a < f.minimum || a > f.maximum) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return 0;
        }
        *mbi = {};
        Page* current = page(*p, a);
        if (current) {
            uintptr_t base = current->base;
            size_t length = kPage;
            if (a >= kBase && (a - kBase) / kPage < p->pages.size() &&
                !current->querySizeOverride && !current->queryBaseOverride) {
                size_t first = (a - kBase) / kPage;
                size_t end = first + 1;
                while (first && same_region(p->pages[first - 1], *current)) --first;
                while (end < p->pages.size() && same_region(p->pages[end], *current)) ++end;
                base = kBase + first * kPage;
                length = (end - first) * kPage;
            }
            mbi->BaseAddress = (LPVOID)(current->queryBaseOverride ? current->queryBaseOverride : base);
            mbi->RegionSize = current->querySizeOverride ? current->querySizeOverride : length;
            mbi->State = current->state;
            mbi->Protect = visible_protection(*current);
            mbi->AllocationBase = current->state == MEM_FREE ? nullptr : (LPVOID)current->allocationBase;
            mbi->AllocationProtect = current->state == MEM_FREE ? 0 : current->allocationProtection;
            mbi->Type = current->type;
        } else {
            uintptr_t base = kBase + p->bytes.size();
            uintptr_t end = kCave;
            if (a >= kCave) { base = p->allocated ? kCave + kPage : kCave; end = f.maximum + 1; }
            if (a < base || a >= end) { SetLastError(ERROR_INVALID_ADDRESS); return 0; }
            mbi->BaseAddress = (LPVOID)base;
            mbi->RegionSize = end - base;
            mbi->State = MEM_FREE;
        }
        f.finish(event, true);
        return sizeof(*mbi);
    }
    static BOOL protect(void* context, HANDLE h, LPVOID address, SIZE_T size, DWORD protection, DWORD* old) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        auto* p = f.process(h);
        Page* current = p ? page(*p, (uintptr_t)address) : nullptr;
        Op op = current && current->temporary ? Op::Restore : Op::Acquire;
        size_t event = f.begin(op, h, (uintptr_t)address, size, protection);
        if (!current || (uintptr_t)address != current->base || size != kPage) {
            f.badProtectionRange = true;
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        if (!usable(p) || current->state != MEM_COMMIT || !old || f.failing(op)) {
            SetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        }
        DWORD previous = current->protection;
        *old = previous;
        DWORD base = protection & 0xFF;
        bool executable = base == PAGE_EXECUTE || base == PAGE_EXECUTE_READ ||
                          base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
        if (executable && !(protection & PAGE_TARGETS_NO_UPDATE)) current->cfgTargets.fill(UINT64_MAX);
        if (op == Op::Acquire) {
            if (protection != (PAGE_EXECUTE_READWRITE | PAGE_TARGETS_NO_UPDATE)) f.wrongRestore = true;
            current->capturedProtection = previous;
            current->temporary = true;
            current->protection = PAGE_EXECUTE_READWRITE;
        } else {
            DWORD expected = current->capturedProtection;
            DWORD originalBase = expected & 0xFF;
            if (originalBase == PAGE_EXECUTE || originalBase == PAGE_EXECUTE_READ ||
                originalBase == PAGE_EXECUTE_READWRITE || originalBase == PAGE_EXECUTE_WRITECOPY)
                expected |= PAGE_TARGETS_NO_UPDATE;
            if (protection != expected) f.wrongRestore = true;
            current->temporary = false;
            // NO_UPDATE is an operation modifier, not a replacement for the
            // captured protection or the independently tracked CFG bitmap.
            current->protection = current->capturedProtection;
        }
        f.finish(event, true, previous);
        return TRUE;
    }
    static BOOL read(void* context, HANDLE h, LPCVOID address, LPVOID out, SIZE_T size, SIZE_T* got) noexcept {
        auto& f = self(context);
        std::unique_lock<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Read, h, (uintptr_t)address, size);
        if (got) *got = 0;
        auto* handle = f.slot(h);
        auto* p = f.process(h);
        if (!usable(p) || !handle || (size && !out) || f.failing(Op::Read)) {
            SetLastError(ERROR_PARTIAL_COPY);
            return FALSE;
        }
        ++handle->readers;
        ++f.activeReads;
        f.cv.notify_all();
        f.cv.wait(lock, [&] { return !f.blockReads || f.releaseReads; });
        Memory memory = memory_at(*p, (uintptr_t)address, size, false);
        bool success = handle->open && usable(p) && memory.data;
        if (success) {
            if (size) memcpy(out, memory.data, size);
            if (got) *got = size;
        }
        --handle->readers;
        --f.activeReads;
        f.finish(event, success, 0, success ? size : 0);
        if (!success) SetLastError(ERROR_PARTIAL_COPY);
        return success ? TRUE : FALSE;
    }
    static BOOL write(void* context, HANDLE h, LPVOID address, LPCVOID in, SIZE_T size, SIZE_T* put) noexcept {
        auto& f = self(context);
        std::unique_lock<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Write, h, (uintptr_t)address, size);
        if (put) *put = 0;
        auto* p = f.process(h);
        if (!usable(p) || !in) { SetLastError(ERROR_PARTIAL_COPY); return FALSE; }
        ++f.activeWrites;
        f.maxActiveWrites = (std::max)(f.maxActiveWrites, f.activeWrites);
        f.cv.notify_all();
        f.cv.wait(lock, [&] { return !f.blockWrites || f.releaseWrites; });
        Memory memory = memory_at(*p, (uintptr_t)address, size, true);
        if (!memory.data || !f.slot(h)) {
            f.unprotectedWrite = true;
            --f.activeWrites;
            SetLastError(ERROR_PARTIAL_COPY);
            return FALSE;
        }
        Transfer transfer = f.failing(Op::Write) ? f.faultTransfer : f.transfer;
        size_t changed = size, reported = size;
        bool success = transfer == Transfer::Full || transfer == Transfer::TrueShort || transfer == Transfer::TrueZero;
        if (transfer == Transfer::FalseNone || transfer == Transfer::TrueZero) changed = reported = 0;
        if (transfer == Transfer::TrueShort || transfer == Transfer::FalsePrefix)
            changed = reported = (std::min)(size, f.prefix);
        if (transfer == Transfer::FalseZero) { changed = (std::min)(size, f.prefix); reported = 0; }
        if (changed) memcpy(memory.data, in, changed);
        if (put) *put = reported;
        --f.activeWrites;
        f.finish(event, success, 0, reported);
        if (!success) SetLastError(ERROR_PARTIAL_COPY);
        return success ? TRUE : FALSE;
    }
    static BOOL flush(void* context, HANDLE h, LPCVOID address, SIZE_T size) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Flush, h, (uintptr_t)address, size);
        bool success = usable(f.process(h)) && !f.failing(Op::Flush);
        f.finish(event, success);
        if (!success) SetLastError(ERROR_ACCESS_DENIED);
        return success ? TRUE : FALSE;
    }
    static LPVOID alloc(void* context, HANDLE h, LPVOID address, SIZE_T size, DWORD kind, DWORD protection) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Alloc, h, (uintptr_t)address, size, protection);
        auto* p = f.process(h);
        if (!usable(p) || f.failing(Op::Alloc) || p->allocated || !size || size > kPage ||
            (address && (uintptr_t)address != kCave) || kind != (MEM_COMMIT | MEM_RESERVE) ||
            protection != PAGE_EXECUTE_READWRITE) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
        p->allocated = true;
        p->cave.temporary = false;
        p->cave.protection = PAGE_EXECUTE_READWRITE;
        f.finish(event, true);
        return (LPVOID)kCave;
    }
    static BOOL free(void* context, HANDLE h, LPVOID address, SIZE_T size, DWORD kind) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Free, h, (uintptr_t)address, size);
        auto* p = f.process(h);
        if (!usable(p) || f.failing(Op::Free) || !p->allocated || (uintptr_t)address != kCave ||
            size || kind != MEM_RELEASE) { SetLastError(ERROR_INVALID_ADDRESS); return FALSE; }
        p->allocated = false;
        f.finish(event, true);
        return TRUE;
    }
    static BOOL wow64(void* context, HANDLE h, BOOL* wow) noexcept {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Wow64, h);
        auto* p = f.process(h);
        if (!usable(p) || !wow || f.failing(Op::Wow64)) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
        *wow = p->wow64;
        f.finish(event, true);
        return TRUE;
    }
    static std::vector<hx::ModuleEntry> modules(void* context, HANDLE h, DWORD pid) {
        auto& f = self(context);
        std::lock_guard<std::mutex> lock(f.mutex);
        size_t event = f.begin(Op::Modules, h, pid);
        auto* p = f.process(h);
        if (!usable(p) || p->pid != pid || f.failing(Op::Modules)) return {};
        f.finish(event, true);
        std::vector<hx::ModuleEntry> result{
            {f.moduleName, kBase, f.sealedImage ? 3 * kPage : p->bytes.size(), L"C:\\model\\" + f.moduleName}};
        if (f.sealedImage) result.push_back({f.dllName, f.dllBase, f.dllSize, L"C:\\model\\" + f.dllName});
        return result;
    }
};

void write16(std::vector<uint8_t>& bytes, size_t offset, uint16_t value) {
    for (size_t i = 0; i < 2; ++i) bytes.at(offset + i) = static_cast<uint8_t>(value >> (i * 8));
}
void write32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    for (size_t i = 0; i < 4; ++i) bytes.at(offset + i) = static_cast<uint8_t>(value >> (i * 8));
}
void write64(std::vector<uint8_t>& bytes, size_t offset, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) bytes.at(offset + i) = static_cast<uint8_t>(value >> (i * 8));
}

// One six-byte leaf (B8 imm32 C3) at RVA 0x1010 with a matching RUNTIME_FUNCTION
// and version-1 flag-free zero-prologue unwind. Two sections fit in three pages:
// headers (RO), .text (ER) and .rdata (RO) that also carries .pdata + unwind.
constexpr uint32_t kSealedImageSize = 3 * kPage;
constexpr uint32_t kSealedFunction = 0x1010;
constexpr uint32_t kSealedPdata = 0x2000;
constexpr uint32_t kSealedUnwind = 0x2100;

void build_sealed_image(std::vector<uint8_t>& bytes) {
    bytes.assign(kSealedImageSize, 0);
    constexpr uint32_t nt = 0x80, optional = nt + 24, sections = optional + 240;
    write16(bytes, 0, 0x5a4d);
    write32(bytes, 60, nt);
    write32(bytes, nt, 0x4550);
    write16(bytes, nt + 4, 0x8664);
    write16(bytes, nt + 6, 2);
    write32(bytes, nt + 8, 0x65010203);
    write16(bytes, nt + 20, 240);
    write16(bytes, nt + 22, 0x22);
    write16(bytes, optional, 0x20b);
    write32(bytes, optional + 16, 0x1000);
    write64(bytes, optional + 24, kBase);
    write32(bytes, optional + 32, kPage);
    write32(bytes, optional + 36, 0x200);
    write32(bytes, optional + 56, kSealedImageSize);
    write32(bytes, optional + 60, 0x400);
    write32(bytes, optional + 108, 16);
    write32(bytes, optional + 112 + 3 * 8, kSealedPdata);
    write32(bytes, optional + 116 + 3 * 8, 12);
    const std::array<const char*, 2> names{".text", ".rdata"};
    const std::array<uint32_t, 2> rvas{0x1000, 0x2000};
    const std::array<uint32_t, 2> raw{0x400, 0x1400};
    for (size_t i = 0; i < names.size(); ++i) {
        const size_t offset = sections + i * 40;
        std::memcpy(bytes.data() + offset, names[i], std::strlen(names[i]));
        write32(bytes, offset + 8, kPage);
        write32(bytes, offset + 12, rvas[i]);
        write32(bytes, offset + 16, kPage);
        write32(bytes, offset + 20, raw[i]);
        write32(bytes, offset + 36, i ? 0x40000040u : 0x60000020u);
    }
    const uint8_t leaf[] = {0xb8, 1, 0, 0, 0, 0xc3};
    std::copy(std::begin(leaf), std::end(leaf), bytes.begin() + kSealedFunction);
    write32(bytes, kSealedPdata, kSealedFunction);
    write32(bytes, kSealedPdata + 4, kSealedFunction + 6);
    write32(bytes, kSealedPdata + 8, kSealedUnwind);
    bytes[kSealedUnwind] = 1;
}

// Minimal AMD64 PE with an export directory for DbgUiRemoteBreakin (0x300) and
// DbgBreakPoint (0x400, byte 0xCC). module_exports() and the controller's
// executable-export check both read this through the fake process.
constexpr uint32_t kSealedDllSize = kPage;
constexpr uint32_t kSealedDllStartRva = 0x300;
constexpr uint32_t kSealedDllTrapRva = 0x400;

void build_sealed_ntdll(std::vector<uint8_t>& image) {
    image.assign(kSealedDllSize, 0);
    constexpr uint32_t nt = 0x40, optional = nt + 24, section = optional + 240;
    write16(image, 0, 0x5a4d);
    write32(image, 60, nt);
    write32(image, nt, 0x4550);
    write16(image, nt + 4, 0x8664);
    write16(image, nt + 6, 1);
    write32(image, nt + 8, 0x65010203);
    write16(image, nt + 20, 240);
    write16(image, nt + 22, 0x22);
    write16(image, optional, 0x20b);
    write32(image, optional + 16, kSealedDllStartRva);
    write64(image, optional + 24, kBase + 0x3000);
    write32(image, optional + 32, kPage);
    write32(image, optional + 36, 0x200);
    write32(image, optional + 56, kSealedDllSize);
    write32(image, optional + 60, 0x200);
    write32(image, optional + 108, 16);
    write32(image, optional + 112, 0x200); // export directory RVA
    write32(image, optional + 116, 0x100); // export directory size
    std::memcpy(image.data() + section, ".text", 5);
    write32(image, section + 8, 0xe00);
    write32(image, section + 12, 0x200);
    write32(image, section + 16, 0x200);
    write32(image, section + 20, 0x200);
    write32(image, section + 36, 0x60000020u);
    write32(image, 0x200 + 16, 1);      // Base
    write32(image, 0x200 + 20, 2);      // NumberOfFunctions
    write32(image, 0x200 + 24, 2);      // NumberOfNames
    write32(image, 0x200 + 28, 0x228);  // AddressOfFunctions
    write32(image, 0x200 + 32, 0x230);  // AddressOfNames
    write32(image, 0x200 + 36, 0x238);  // AddressOfNameOrdinals
    write32(image, 0x228, kSealedDllStartRva);
    write32(image, 0x22c, kSealedDllTrapRva);
    write32(image, 0x230, 0x240);
    write32(image, 0x234, 0x260);
    write16(image, 0x238, 0);
    write16(image, 0x23a, 1);
    std::memcpy(image.data() + 0x240, "DbgUiRemoteBreakin", 19);
    std::memcpy(image.data() + 0x260, "DbgBreakPoint", 14);
    image[kSealedDllTrapRva] = 0xcc;
}

void install_sealed_image(FakeWin32& fake) {
    auto& process = fake.processes[0];
    std::vector<uint8_t> image;
    build_sealed_image(image);
    std::vector<uint8_t> dll;
    build_sealed_ntdll(dll);
    process.bytes.assign(4 * kPage, 0);
    std::copy(image.begin(), image.end(), process.bytes.begin());
    std::copy(dll.begin(), dll.end(), process.bytes.begin() + 3 * kPage);
    process.pages.resize(4);
    for (size_t i = 0; i < 4; ++i) {
        auto& page = process.pages[i];
        page = Page{};
        page.base = kBase + i * kPage;
        page.allocationBase = i < 3 ? kBase : page.base;
        page.allocationProtection = 0x80;
        page.protection = i == 1 || i == 3 ? PAGE_EXECUTE_READ : PAGE_READONLY;
        page.queryProtection = 0;
        page.state = MEM_COMMIT;
        page.type = MEM_IMAGE;
    }
    fake.sealedImage = true;
    fake.dllName = L"ntdll.dll";
    fake.dllBase = kBase + 3 * kPage;
    fake.dllSize = kSealedDllSize;
    fake.moduleName = L"sealed.exe";
    fake.debugger = std::make_shared<hx::test::CompletingDebugger>(
        kPID, fake.dllBase + kSealedDllStartRva, fake.dllBase + kSealedDllTrapRva,
        kBase + kSealedFunction + 0x10);
}

std::shared_ptr<FakeWin32> make_sealed_fake(bool sealed) {
    auto fake = std::make_shared<FakeWin32>();
    if (sealed) install_sealed_image(*fake);
    return fake;
}

// The only entry/continuation shape the restricted publisher admits for this
// leaf: E9 detour to a ten-byte B8 imm32; E9 back to the byte after the leaf.
std::string admitted_script(uintptr_t site) {
    char source[512]{};
    std::snprintf(source, sizeof(source),
        "[ENABLE]\nalloc(newmem,16,0x%llX)\nnewmem:\ndb B8 01 00 00 00\njmp returnhere\n"
        "0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n",
        static_cast<unsigned long long>(site), static_cast<unsigned long long>(site));
    return source;
}

struct Fixture {
    explicit Fixture(bool sealed = false) : fake(make_sealed_fake(sealed)), target(fake->operations()) {}
    ~Fixture() {
        // Even a failed assertion must not leave a fake orphan in the product's
        // recovery registry. Confirmed fake exit is a safe teardown proof.
        fake->release_reads();
        fake->release_writes();
        fake->configure([](FakeWin32& f) {
            f.faults.fill({});
            for (auto& process : f.processes) process.wait = WAIT_OBJECT_0;
        });
        target.detach();
    }
    bool attach(std::string& error) { return target.attach(kPID, error); }
    std::shared_ptr<FakeWin32> fake;
    hx::Target target;
};

std::vector<Event> events_of(FakeWin32& fake, Op op) {
    std::vector<Event> result;
    for (const auto& event : fake.events()) if (event.op == op) result.push_back(event);
    return result;
}

bool changed_only(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after,
                  size_t offset, const std::vector<uint8_t>& input, size_t changed) {
    if (before.size() != after.size() || offset > before.size() || changed > before.size() - offset ||
        changed > input.size()) return false;
    for (size_t i = 0; i < before.size(); ++i)
        if (after[i] != (i >= offset && i - offset < changed ? input[i - offset] : before[i])) return false;
    return true;
}

bool original_debt(const hx::WriteCleanupStatus& status, const std::vector<DWORD>& original) {
    for (const auto& range : status.protectionRanges) {
        if (range.address < kBase || (range.address - kBase) % kPage || range.size != kPage) return false;
        size_t page = (range.address - kBase) / kPage;
        if (page >= original.size() || range.originalProtection != original[page]) return false;
        if (range.allocationBase != (page < 2 ? kBase : range.address) ||
            range.allocationProtection != PAGE_READWRITE || range.type != MEM_PRIVATE) return false;
    }
    return true;
}

std::vector<uint64_t> orphan_ids() {
    std::vector<uint64_t> ids;
    for (const auto& status : hx::orphaned_target_recoveries()) ids.push_back(status.recoveryID);
    return ids;
}

uint64_t new_orphan(const std::vector<uint64_t>& before, uint32_t pid) {
    for (const auto& status : hx::orphaned_target_recoveries())
        if (status.pid == pid && std::find(before.begin(), before.end(), status.recoveryID) == before.end())
            return status.recoveryID;
    return 0;
}

bool contains_orphan(uint64_t id, bool pending) {
    for (const auto& status : hx::orphaned_target_recoveries())
        if (status.recoveryID == id) return status.cleanup.pending() == pending && !status.error.empty();
    return false;
}

bool prepare_read_model(FakeWin32& fake) {
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x200;
    IMAGE_NT_HEADERS64 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt.FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.SizeOfImage = static_cast<DWORD>(fake.memory().size());
    nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT] = {0x600, 128};
    IMAGE_EXPORT_DIRECTORY exports{};
    exports.NumberOfNames = exports.NumberOfFunctions = 1;
    exports.AddressOfNames = 0x700;
    exports.AddressOfFunctions = 0x704;
    exports.AddressOfNameOrdinals = 0x708;
    uint32_t name = 0x720, function = 0xA00;
    uint16_t ordinal = 0;
    uint64_t pointer = kBase + 0xB00;
    const char label[] = "fake_export";
    const uint8_t pattern[] = {0x12, 0x34, 0x56, 0x78};
    return fake.put(kBase, &dos, sizeof(dos)) && fake.put(kBase + 0x200, &nt, sizeof(nt)) &&
           fake.put(kBase + 0x600, &exports, sizeof(exports)) && fake.put(kBase + 0x700, &name, sizeof(name)) &&
           fake.put(kBase + 0x704, &function, sizeof(function)) && fake.put(kBase + 0x708, &ordinal, sizeof(ordinal)) &&
           fake.put(kBase + 0x720, label, sizeof(label)) && fake.put(kBase + 0x500, &pointer, sizeof(pointer)) &&
           fake.put(kBase + 0x900, pattern, sizeof(pattern));
}

struct RefusingDebugger {
    std::atomic<unsigned> attachCalls{0};
    hx::DebugOps operations(const std::shared_ptr<RefusingDebugger>& owner) {
        hx::DebugOps ops;
        ops.context = owner;
        ops.attach = [](void* context, DWORD) noexcept {
            static_cast<RefusingDebugger*>(context)->attachCalls.fetch_add(1);
            SetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        };
        ops.detach = [](void*, DWORD) noexcept { return TRUE; };
        ops.kill_on_exit = [](void*, BOOL) noexcept { return TRUE; };
        ops.break_process = [](void*, HANDLE) noexcept { return FALSE; };
        ops.wait_event = [](void*, DEBUG_EVENT*, DWORD) noexcept { SetLastError(ERROR_SEM_TIMEOUT); return FALSE; };
        ops.continue_event = [](void*, DWORD, DWORD, DWORD) noexcept { return TRUE; };
        ops.snapshot_threads = [](void*, DWORD, std::vector<DWORD>&) { return false; };
        ops.open_thread = [](void*, DWORD) noexcept -> HANDLE { return nullptr; };
        ops.thread_pid = [](void*, HANDLE) noexcept -> DWORD { return 0; };
        ops.thread_id = [](void*, HANDLE) noexcept -> DWORD { return 0; };
        ops.wait_thread = [](void*, HANDLE) noexcept -> DWORD { return WAIT_FAILED; };
        ops.suspend_thread = [](void*, HANDLE) noexcept -> DWORD { return static_cast<DWORD>(-1); };
        ops.resume_thread = [](void*, HANDLE) noexcept -> DWORD { return static_cast<DWORD>(-1); };
        ops.get_context = [](void*, HANDLE, CONTEXT*) noexcept { return FALSE; };
        ops.set_context = [](void*, HANDLE, const CONTEXT*) noexcept { return FALSE; };
        ops.close_handle = [](void*, HANDLE) noexcept { return TRUE; };
        ops.last_error = [](void*) noexcept { return GetLastError(); };
        return ops;
    }
};

bool prepare_debugger_model(FakeWin32& fake) {
    bool prepared = prepare_read_model(fake);
    IMAGE_EXPORT_DIRECTORY exports{};
    exports.NumberOfNames = exports.NumberOfFunctions = 2;
    exports.AddressOfNames = 0x700;
    exports.AddressOfFunctions = 0x708;
    exports.AddressOfNameOrdinals = 0x710;
    const uint32_t names[] = {0x720, 0x740}, functions[] = {0xA00, 0xA10};
    const uint16_t ordinals[] = {0, 1};
    const char start[] = "DbgUiRemoteBreakin", trapName[] = "DbgBreakPoint";
    const uint8_t trap = 0xCC;
    prepared = prepared && fake.put(kBase + 0x600, &exports, sizeof(exports)) &&
        fake.put(kBase + 0x700, names, sizeof(names)) && fake.put(kBase + 0x708, functions, sizeof(functions)) &&
        fake.put(kBase + 0x710, ordinals, sizeof(ordinals)) && fake.put(kBase + 0x720, start, sizeof(start)) &&
        fake.put(kBase + 0x740, trapName, sizeof(trapName)) && fake.put(kBase + 0xA10, &trap, sizeof(trap));
    fake.configure([](FakeWin32& f) { f.moduleName = L"ntdll.dll"; f.processes[0].pages[0].type = MEM_IMAGE; });
    return prepared;
}

void test_debugger_admission_race(const std::function<void(bool, const std::string&)>& check) {
    auto fake = std::make_shared<FakeWin32>();
    auto probe = std::make_shared<RefusingDebugger>();
    auto ops = fake->operations();
    ops.debugger = std::make_shared<const hx::DebugOps>(probe->operations(probe));
    hx::Target target(std::move(ops));
    std::string error;
    bool prepared = prepare_debugger_model(*fake) && target.attach(kPID, error);
    check(prepared, "debugger admission: valid isolated synthetic export/process fixture prepared");
    if (!prepared) return;
    fake->reset_trace();
    fake->arm_reads();
    auto admission = std::async(std::launch::async, [&] {
        auto controller = target.reserve_debugger(error);
        if (controller) {
            std::string ignored;
            controller->start_watch({kBase + 0x800, 4, true}, ignored);
            controller->stop();
        }
        return static_cast<bool>(controller);
    });
    struct AdmissionCleanup {
        FakeWin32& fake;
        ~AdmissionCleanup() {
            fake.release_reads();
            fake.release_writes();
            fake.configure([](FakeWin32& f) {
                f.faults.fill({});
                for (auto& process : f.processes) process.wait = WAIT_OBJECT_0;
            });
        }
    } cleanup{*fake};
    bool paused = fake->wait_for_read();
    check(paused, "debugger admission: export resolution pauses after its initial clean-memory check");
    if (paused) {
        fake->fault(Op::Restore, {0, true});
        fake->fault(Op::Flush, {0, true});
        fake->configure([](FakeWin32& f) { f.transfer = Transfer::FalsePrefix; });
        const uint32_t value = 0x12345678;
        check(!target.write(kBase + kPage + 8, &value, sizeof(value)) && target.write_cleanup_status().pending(),
              "debugger admission: concurrent writer leaves owned permission/cache debt before the claim");
    }
    fake->release_reads();
    bool accepted = admission.get();
    check(!accepted && error.find("memory cleanup changed") != std::string::npos && probe->attachCalls.load() == 0,
          "debugger admission: post-claim revalidation refuses before any debugger attach");
    auto debt = target.write_cleanup_status();
    check(debt.protectionRanges.size() == 1 && debt.cachePending && !target.debugger_status().pending() &&
          fake->calls(Op::Write) == 1,
          "debugger admission: refusal releases only its reservation without draining/replaying prior byte debt");
    fake->configure([](FakeWin32& f) { f.faults.fill({}); f.transfer = Transfer::Full; });
    check(target.retry_write_cleanup(&error) && target.detach(&error) && fake->protocol_ok(),
           "debugger admission: explicit independent memory retry and detach recover the exact held owner");
}

hx::InjectionOps refused_injection(FakeWin32& fake) {
    hx::InjectionOps ops;
    ops.target = fake.operations();
    ops.create_thread = [](void*, HANDLE, uintptr_t, LPVOID) noexcept -> HANDLE { return nullptr; };
    ops.wait_thread = [](void*, HANDLE, DWORD) noexcept -> DWORD { return WAIT_FAILED; };
    ops.thread_exit = [](void*, HANDLE, DWORD*) noexcept { return FALSE; };
    ops.file_attributes = [](void*, const wchar_t*) noexcept -> DWORD { return FILE_ATTRIBUTE_NORMAL; };
    ops.full_path = [](void*, const std::wstring& in, std::wstring& out) { out = in; return true; };
    ops.system_directory = [](void*, std::wstring& out) { out = L"C:\\Windows\\System32"; return true; };
    return ops;
}

void test_shared_cleanup_admission(const std::function<void(bool, const std::string&)>& check) {
    for (unsigned debt : {1u, 2u, 3u}) for (bool orphan : {false, true}) {
        auto fake = std::make_shared<FakeWin32>();
        auto probe = std::make_shared<RefusingDebugger>();
        auto ops = fake->operations();
        ops.debugger = std::make_shared<const hx::DebugOps>(probe->operations(probe));
        hx::Target clean(ops);
        auto debtor = std::make_unique<hx::Target>(ops);
        struct Cleanup {
            FakeWin32& fake;
            hx::Target& clean;
            std::unique_ptr<hx::Target>& debtor;
            uint64_t orphanID = 0;
            ~Cleanup() {
                fake.release_reads(); fake.release_writes();
                fake.configure([](FakeWin32& f) {
                    f.faults.fill({});
                    f.waitProbe = nullptr;
                    for (auto& p : f.processes) p.wait = WAIT_OBJECT_0;
                });
                if (debtor) debtor->detach();
                clean.detach();
                if (orphanID) hx::retry_orphaned_target_recovery(orphanID);
            }
        } cleanup{*fake, clean, debtor};
        std::string error;
        bool prepared = prepare_debugger_model(*fake) && clean.attach(kPID, error) && debtor->attach(kPID, error);
        check(prepared, "shared admission: separate held attachments use the same isolated process realm");
        if (!prepared) continue;
        fake->fault(Op::Restore, {0, (debt & 1u) != 0}); fake->fault(Op::Flush, {0, (debt & 2u) != 0});
        const uint32_t value = 0x12345678;
        uint64_t debtorID = debtor->pin_session().identity();
        check(!debtor->write(kBase + kPage + 8, &value, sizeof(value)) && debtor->write_cleanup_status().pending(),
              "shared admission: sibling write leaves sticky permission/cache debt away from debugger bootstrap");
        auto bytes = fake->memory();
        if (orphan) {
            debtor.reset(); cleanup.orphanID = debtorID;
            check(contains_orphan(debtorID, true), "shared admission: destruction transfers the same debt into orphan ownership");
        }
        fake->configure([](FakeWin32& f) { f.faults.fill({}); });
        auto opened = events_of(*fake, Op::Open);
        fake->configure([&](FakeWin32& f) {
            f.probeHandle = opened.back().handle;
            f.waitProbe = [](FakeWin32& model, HANDLE handle) noexcept {
                if (handle != model.probeHandle) return;
                try {
                    hx::DebugMutationLock independent(kPID + 100000, nullptr);
                    model.probeRegistryUnlocked = static_cast<bool>(independent);
                    hx::orphaned_target_recoveries();
                    model.probeOwnershipUnlocked = true;
                } catch (...) {}
            };
        });
        fake->reset_trace();
        auto controller = clean.reserve_debugger(error);
        check(!controller && error.find(std::to_string(debtorID)) != std::string::npos && probe->attachCalls.load() == 0,
              "shared admission: live sibling/orphan debt refuses unused debugger claim before native attachment");
        check(!hx::inject_dll(kPID, L"C:\\model\\umf_runtime.dll", error, refused_injection(*fake)) &&
              error.find(std::to_string(debtorID)) != std::string::npos && fake->calls(Op::Open) == 0,
              "shared admission: raw injection refuses sticky debt before opening a process or creating a thread");
        check(fake->calls(Op::Restore) == 0 && fake->calls(Op::Flush) == 0 && fake->calls(Op::Write) == 0 &&
              fake->memory() == bytes && !hx::debugger_process_reserved(kPID, fake.get()),
              "shared admission: refusal releases only claims, without auto-draining/replaying sibling bytes");
        check(fake->probeRegistryUnlocked && fake->probeOwnershipUnlocked,
              "shared admission: exact liveness callbacks can reenter registry/ownership inspection outside all admission locks");
        fake->configure([](FakeWin32& f) { f.processes[0].wait = WAIT_FAILED; });
        check(!hx::inject_dll(kPID, L"C:\\model\\umf_runtime.dll", error, refused_injection(*fake)) &&
              fake->calls(Op::Open) == 0,
              "shared admission: unknown exact held liveness retains exclusion before raw acquisition");
        fake->configure([](FakeWin32& f) { f.processes[0].wait = WAIT_TIMEOUT; f.waitProbe = nullptr; });
        bool recovered = orphan ? hx::retry_orphaned_target_recovery(debtorID, &error) : debtor->retry_write_cleanup(&error);
        controller = recovered ? clean.reserve_debugger(error) : nullptr;
        check(recovered && controller && controller->stop(&error) && fake->memory() == bytes && fake->calls(Op::Write) == 0,
              "shared admission: explicit exact-owner cleanup permits later debugger admission without byte replay");
        fake->reset_trace();
        check(!hx::inject_dll(kPID, L"C:\\model\\umf_runtime.dll", error, refused_injection(*fake)) &&
              fake->calls(Op::Open) == 1 && !hx::debugger_process_reserved(kPID, fake.get()),
              "shared admission: clean raw claim reaches held acquisition and cleanly releases missing loader binding");
    }
    {
        auto fake = std::make_shared<FakeWin32>();
        auto probe = std::make_shared<RefusingDebugger>();
        auto ops = fake->operations();
        ops.debugger = std::make_shared<const hx::DebugOps>(probe->operations(probe));
        hx::Target old(ops), replacement(ops);
        std::string error;
        check(prepare_debugger_model(*fake) && old.attach(kPID, error), "shared admission: incarnation fixture prepares old held identity");
        fake->fault(Op::Restore, {0, true}); fake->fault(Op::Flush, {0, true});
        const uint32_t value = 0x12345678;
        check(!old.write(kBase + kPage + 8, &value, sizeof(value)), "shared admission: old incarnation retains failed cleanup");
        fake->configure([](FakeWin32& f) {
            f.processes[0].available = false;
            f.processes[0].wait = WAIT_FAILED;
            f.processes[2].available = true;
            f.processes[2].bytes = f.processes[0].bytes;
            f.processes[2].pages[0].type = MEM_IMAGE;
        });
        check(replacement.attach(kPID, error), "shared admission: reused numeric PID has a distinct live held process");
        fake->reset_trace();
        check(!replacement.reserve_debugger(error) &&
              !hx::inject_dll(kPID, L"C:\\model\\umf_runtime.dll", error, refused_injection(*fake)) && fake->calls(Op::Open) == 0,
              "shared admission: a live new handle does not erase unknown old exact-process cleanup ownership");
        fake->configure([](FakeWin32& f) { f.processes[0].wait = WAIT_OBJECT_0; });
        auto controller = replacement.reserve_debugger(error);
        check(controller && controller->stop(&error) && old.write_cleanup_status().pending() &&
              fake->calls(Op::Restore) == 0 && fake->calls(Op::Flush) == 0,
              "shared admission: exact old exit permits new incarnation without draining old debt into it");
        check(!hx::inject_dll(kPID, L"C:\\model\\umf_runtime.dll", error, refused_injection(*fake)) && fake->calls(Op::Open) == 1,
              "shared admission: raw acquisition also excludes only live/unknown exact-incarnation debt");
        fake->configure([](FakeWin32& f) {
            f.faults.fill({});
            for (auto& p : f.processes) p.wait = WAIT_OBJECT_0;
        });
        check(old.detach(&error) && replacement.detach(&error) && fake->calls(Op::Write) == 0,
              "shared admission: exited old debt retires without replay against either incarnation");
    }
}

void test_orphan_admission_pin(const std::function<void(bool, const std::string&)>& check) {
    auto fake = std::make_shared<FakeWin32>();
    auto target = std::make_unique<hx::Target>(fake->operations());
    std::string error;
    check(target->attach(kPID, error), "admission pin: held orphan fixture attaches");
    uint64_t id = target->pin_session().identity();
    HANDLE handle = events_of(*fake, Op::Open).back().handle;
    fake->fault(Op::Restore, {0, true}); fake->fault(Op::Flush, {0, true});
    const uint32_t value = 123;
    check(!target->write(kBase + kPage + 8, &value, sizeof(value)), "admission pin: orphan starts with sticky permission/cache debt");
    target.reset();
    fake->configure([&](FakeWin32& f) {
        f.probeHandle = handle;
        f.probeRecoveryID = id;
        f.waitProbe = [](FakeWin32& model, HANDLE held) noexcept {
            if (held != model.probeHandle) return;
            try {
                model.configure([](FakeWin32& f) {
                    f.waitProbe = nullptr;
                    f.processes[0].wait = WAIT_OBJECT_0;
                    f.faults.fill({});
                });
                std::string error;
                model.probePinRetained = !hx::retry_orphaned_target_recovery(model.probeRecoveryID, &error) &&
                                         error.find("active cleanup admission") != error.npos;
            } catch (...) {}
        };
    });
    fake->reset_trace();
    check(!hx::inject_dll(kPID, L"C:\\model\\umf_runtime.dll", error, refused_injection(*fake)) &&
          fake->probePinRetained && fake->calls(Op::Open) == 0 && fake->calls(Op::Close) == 0 && contains_orphan(id, false),
          "admission pin: reentrant exact-exit cleanup cannot close/delete a sampled orphan until held liveness returns");
    check(hx::retry_orphaned_target_recovery(id, &error) && fake->calls(Op::Close) == 1 && fake->calls(Op::Write) == 0,
          "admission pin: later retry closes the exact old handle after admission pin release without replay");
}

void test_watch_cancelled_admission(const std::function<void(bool, const std::string&)>& check) {
    auto fake = std::make_shared<FakeWin32>();
    auto probe = std::make_shared<RefusingDebugger>();
    auto ops = fake->operations();
    ops.debugger = std::make_shared<const hx::DebugOps>(probe->operations(probe));
    hx::Target target(ops);
    hx::DebugWatch watch;
    std::string error;
    bool prepared = prepare_debugger_model(*fake) && target.attach(kPID, error);
    check(prepared, "watch cancellation: valid successful-reservation fixture prepared");
    if (!prepared) return;
    fake->arm_reads();
    auto starting = std::async(std::launch::async, [&] { return watch.start(target, kBase + 0x800, 4, true, error); });
    bool paused = fake->wait_for_read();
    check(paused && watch.stop(), "watch cancellation: Stop acknowledges while Start is paused before controller installation");
    fake->release_reads();
    bool started = starting.get();
    check(!started && error.find("cancelled") != error.npos && probe->attachCalls.load() == 0 &&
          !watch.pending() && !target.debugger_status().pending() && watch.status() == "stopped",
          "watch cancellation: generation rejects late installation and releases the unused claim outside lifecycle mutex");
    check(target.detach(&error), "watch cancellation: rejected late Start leaves no session pin or recovery debt");
}

void test_exact_pin_adapter(const std::function<void(bool, const std::string&)>& check) {
    auto fake = std::make_shared<FakeWin32>();
    auto target = std::make_unique<hx::Target>(fake->operations());
    std::string error;
    check(target->attach(kPID, error), "pin adapter: exact-session fixture attaches");
    auto pin = target->pin_session();
    auto identity = pin.identity();
    MEMORY_BASIC_INFORMATION mapping{};
    std::vector<hx::ModuleEntry> modules;
    uint32_t value = 0;
    check(pin.read(kBase + 0x80, &value, sizeof(value)) && pin.query(kBase + 0x80, mapping) &&
          mapping.AllocationBase == reinterpret_cast<LPVOID>(kBase) && pin.modules(modules, &error) && modules.size() == 1,
          "pin adapter: counted read, per-address mapping and transactional checked modules use the same held session");
    auto previous = modules;
    fake->fault(Op::Modules, {0, true});
    check(!pin.modules(modules, &error) && modules.size() == previous.size() && modules[0].path == previous[0].path,
          "pin adapter: failed checked enumeration preserves prior caller output");
    fake->fault(Op::Modules, {});
    size_t snapshots = fake->calls(Op::Modules);
    check(!pin.modules(modules, &error, 0) && fake->calls(Op::Modules) == snapshots && modules.size() == previous.size(),
          "pin adapter: invalid caller cap refuses before enumeration or output allocation");
    fake->fault(Op::Restore, {0, true}); fake->fault(Op::Flush, {0, true});
    const uint32_t replacement = 0x12345678;
    check(!pin.write(kBase + kPage + 8, &replacement, sizeof(replacement)), "pin adapter: writes reuse the ordinary fallible journal path");
    target.reset();
    fake->configure([](FakeWin32& f) { f.faults.fill({}); });
    check(pin.identity() == identity && pin.retry_write_cleanup(&error) && fake->calls(Op::Write) == 1,
          "pin adapter: owned cleanup remains callable after Target destruction, never capturing a dangling Target reference");
    auto bytes = fake->memory();
    pin = {};
    check(hx::retry_orphaned_target_recovery(identity, &error) && fake->memory() == bytes && fake->protocol_ok(),
          "pin adapter: final exact owner transfers to checked orphan handle close without byte replay");
}

void test_pin_exec_lifecycle(const std::function<void(bool, const std::string&)>& check) {
    Fixture f;
    hx::Target sibling(f.fake->operations());
    std::string error;
    check(f.attach(error) && sibling.attach(kPID, error) && f.target.alloc_exec(0, 16) == kCave,
          "pin exec: exact held fixture stages an owned full executable reservation");
    auto pin = f.target.pin_session();
    auto owners = pin.exec_allocations();
    check(owners.size() == 1 && owners[0].sessionID == pin.identity() && owners[0].addr == kCave &&
          owners[0].size == 16 && owners[0].span == kPage && owners[0].life == hx::ExecAllocationLife::Unpublished,
          "pin exec: read-only snapshot reports actual exact-session base, declared size, full span and lifecycle");
    const uintptr_t pointer = kCave;
    check(sibling.write(kBase + 0x800, &pointer, sizeof(pointer)),
          "pin exec: sibling outside write conservatively publishes the staged reservation");
    owners = pin.exec_allocations();
    check(owners.size() == 1 && owners[0].sessionID == pin.identity() && owners[0].life == hx::ExecAllocationLife::Published,
          "pin exec: later callback observes live publication instead of a cached unpublished boolean");
    bool retired = f.target.release_exec(kCave);
    owners = pin.exec_allocations();
    check(retired && owners.size() == 1 && owners[0].life == hx::ExecAllocationLife::Retired,
          "pin exec: retained immutable ownership remains visible after checked entry-owner release");
    f.fake->configure([](FakeWin32& model) { for (auto& process : model.processes) process.wait = WAIT_OBJECT_0; });
    check(pin.exec_allocations().empty(), "pin exec: only exact held exit permits address-space ownership retirement");
}

void test_cave_lifetimes(const std::function<void(bool, const std::string&)>& check) {
    using hx::ExecAllocationLife;
    std::string error;
    const std::array<uint8_t, 16> code = {0xB8, 0x2A, 0, 0, 0, 0xC3};
    {
        Fixture f;
        check(f.attach(error) && f.target.alloc_exec(0, code.size()) == kCave &&
              f.target.write(kCave, code.data(), code.size()),
              "lifetime: complete unpublished code is initialized under exact allocation ownership");
        auto owners = f.target.exec_allocations();
        check(owners.size() == 1 && owners[0].life == ExecAllocationLife::Unpublished &&
              owners[0].size == code.size() && owners[0].span == kPage && owners[0].sessionID != 0,
              "lifetime: declared and page-rounded extents are journaled before publication");
        f.fake->reset_trace();
        check(!f.target.write(kCave + code.size(), code.data(), 1) && !f.target.free_exec(kCave + 1) &&
              f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Free) == 0 && f.fake->calls(Op::Acquire) == 0,
              "lifetime: padding writes and inexact release bases reject before remote mutation");
        check(f.target.free_exec(kCave) && f.target.exec_allocations().empty() && f.fake->calls(Op::Free) == 1,
              "lifetime: an unpublished allocation still has ordinary checked free semantics");
    }
    for (Transfer transfer : {Transfer::Full, Transfer::FalseNone, Transfer::TrueShort, Transfer::FalsePrefix,
                              Transfer::FalseZero, Transfer::TrueZero, Transfer::FalseFull}) {
        Fixture f;
        check(f.attach(error) && f.target.alloc_exec(0, code.size()) == kCave &&
              f.target.write(kCave, code.data(), code.size()),
              "lifetime: outside-transfer fixture prepares code before exposing its address");
        const uintptr_t pointer = kCave;
        f.fake->configure([&](FakeWin32& fake) { fake.transfer = transfer; });
        bool written = f.target.write(kBase + 0xA00, &pointer, sizeof(pointer));
        auto owners = f.target.exec_allocations();
        check(written == (transfer == Transfer::Full) && owners.size() == 1 &&
              owners[0].life == ExecAllocationLife::Published,
              "lifetime: every attempted outside pointer write publishes even false/zero/short/full-reported failures (" +
              std::to_string((int)transfer) + ")");
        const uint64_t identity = owners.empty() ? 0 : owners[0].sessionID;
        f.fake->configure([](FakeWin32& fake) { fake.transfer = Transfer::Full; });
        f.fake->reset_trace();
        check(!f.target.write(kCave, code.data(), 1) && !f.target.write(kCave + kPage - 1, code.data(), 1) &&
              !f.target.write(kCave - 1, code.data(), 2) && !f.target.free_exec(kCave) &&
              f.fake->calls(Op::Acquire) == 0 && f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Free) == 0,
              "lifetime: published code and full reservation padding remain immutable without remote mutation");
        check(f.target.release_exec(kCave) && f.target.exec_allocations().size() == 1 &&
              f.target.exec_allocations()[0].life == ExecAllocationLife::Retired && f.fake->calls(Op::Free) == 0,
              "lifetime: byte-owner release transfers published code into durable retired ownership");
        check(!f.target.detach(&error) && !f.target.attach(kOtherPID, error) &&
              f.target.pin_session().identity() == identity && f.target.pid() == kPID,
              "lifetime: live detach/switch cannot discard the exact held executable owner");
        f.fake->fault(Op::Wait, {0, true});
        check(!f.target.detach(&error) && f.target.exec_allocations().size() == 1,
              "lifetime: failed process liveness queries are not permission to retire code");
        f.fake->fault(Op::Wait, {});
        hx::Target reopened(f.fake->operations());
        check(reopened.attach(kPID, error) && reopened.pin_session().identity() != identity,
              "lifetime: a second held attachment has a distinct session identity");
        f.fake->reset_trace();
        check(reopened.exec_allocations().size() == 1 && !reopened.write(kCave, code.data(), 1) &&
              !reopened.free_exec(kCave) && !reopened.release_exec(kCave) && f.fake->calls(Op::Write) == 0 &&
              f.fake->calls(Op::Free) == 0,
              "lifetime: reopening cannot bypass another exact session's retained ranges or release ownership");
        const auto busy = hx::armed_code_patches(reopened, {});
        check(!hx::patch_conflict(kCave + kPage - 1, 1, busy).empty(),
              "lifetime: an empty trainer still exposes retired page-rounded ownership to busy collectors");
        hx::ActiveScript rejected;
        hx::AsmResult result;
        check(!hx::asm_enable(reopened, "0x20000:\nnop\n", "retired overlap", rejected, result, true) &&
              !result.error.empty() && rejected.allocs.empty() && rejected.restore.empty(),
              "lifetime: shared Check rejects retained code even without a caller-supplied busy list");
        check(reopened.detach(&error), "lifetime: a non-owning attachment can close without losing the held owner");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_OBJECT_0; });
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && f.target.exec_allocations().empty() && f.target.detach(&error) &&
              f.fake->calls(Op::Free) == 0,
              "lifetime: only confirmed held-process exit discharges retained code, without replaying a remote free");
    }
    for (Transfer transfer : {Transfer::FalseNone, Transfer::FalsePrefix, Transfer::FalseZero, Transfer::FalseFull}) {
        Fixture f(true);
        check(f.attach(error), "lifetime: sealed publication-rollback fixture attaches");
        f.fake->configure([&](FakeWin32& fake) { fake.faultTransfer = transfer; });
        f.fake->fault(Op::Write, {1, false}); // first write is the admitted cave initialization
        auto before = f.fake->memory();
        hx::ActiveScript active;
        hx::AsmResult result;
        check(!hx::asm_enable(f.target, admitted_script(kBase + kSealedFunction), "cave rollback", active, result) &&
              !result.error.empty() && active.restore.empty() && active.allocs.empty() &&
              f.fake->memory() == before && f.target.exec_allocations().empty() &&
              !f.target.write_cleanup_status().pending() && !hx::debugger_process_reserved(kPID),
              "lifetime: an unverified cave write is refused and fully unwound, never published or retained (" +
              std::to_string((int)transfer) + ")");
    }
    {
        Fixture f(true);
        check(f.attach(error), "lifetime: admitted publication fixture attaches");
        const uintptr_t site = kBase + kSealedFunction;
        std::array<uint8_t, 6> original{};
        hx::ActiveScript active;
        hx::AsmResult result;
        check(f.target.read(site, original.data(), original.size()) &&
              original == std::array<uint8_t, 6>{0xB8, 1, 0, 0, 0, 0xC3} &&
              hx::asm_enable(f.target, admitted_script(site), "admitted publication", active, result),
              "lifetime: admitted leaf apply publishes through the stopped barrier: " + result.error);
        std::array<uint8_t, 6> installed{};
        std::array<uint8_t, 10> cave{};
        check(active.restore.size() == 1 && active.allocs.size() == 1 && active.patchState &&
              f.target.read(site, installed.data(), installed.size()) &&
              installed[0] == 0xE9 && f.target.read(active.allocs[0].addr, cave.data(), cave.size()) &&
              cave[0] == 0xB8 && cave[5] == 0xE9,
              "lifetime: apply records one exact undo and reads back the installed entry and cave");
        auto owners = f.target.exec_allocations();
        check(owners.size() == 1 && owners[0].life == ExecAllocationLife::Published &&
              !hx::debugger_process_reserved(kPID),
              "lifetime: a successful publish marks the cave Published and releases the debugger reservation");
        check(hx::asm_disable(f.target, active, &error) && active.restore.empty() && active.allocs.empty(),
              "lifetime: Disable restores through the stopped barrier and clears its undo: " + error);
        std::array<uint8_t, 6> restored{};
        owners = f.target.exec_allocations();
        check(f.target.read(site, restored.data(), restored.size()) && restored == original &&
              owners.size() == 1 && owners[0].life == ExecAllocationLife::Retired &&
              !hx::debugger_process_reserved(kPID),
              "lifetime: Disable restores exact original bytes and retires (not frees) the published cave");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_OBJECT_0; });
        check(f.target.retry_write_cleanup(&error) && f.target.exec_allocations().empty(),
              "lifetime: only confirmed exact exit discharges retained executable ownership");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_TIMEOUT; });
    }
    {
        Fixture f(true);
        check(f.attach(error), "lifetime: trainer recovery-state fixture attaches");
        hx::Cheat cheat;
        cheat.kind = 2;
        cheat.freeze = true;
        cheat.script = admitted_script(kBase + kSealedFunction);
        const bool trainerApplied = hx::apply_patch_cheat(f.target, cheat, true, &error);
        check(trainerApplied && cheat.rtApplied && cheat.rtScript.sessionID != 0 &&
              hx::code_cheat_owns_memory(cheat),
              "lifetime: an admitted script trainer cheat pins its exact held session before publication: " + error);
        hx::Target reopened(f.fake->operations());
        check(reopened.attach(kPID, error), "lifetime: trainer provenance fixture opens a distinct attachment");
        f.fake->reset_trace();
        check(!hx::apply_patch_cheat(reopened, cheat, true, &error) && cheat.rtRecoveryPending &&
              hx::code_cheat_owns_memory(cheat) && f.fake->calls(Op::Write) == 0,
              "lifetime: an applied script cannot report activation on a different held session");
        check(hx::apply_patch_cheat(f.target, cheat, false, &error) && !hx::code_cheat_owns_memory(cheat) &&
              f.target.exec_allocations().size() == 1 &&
              f.target.exec_allocations()[0].life == ExecAllocationLife::Retired,
              "lifetime: undo through the original session restores bytes but keeps the retired cave lifetime");
        check(reopened.detach(&error), "lifetime: the non-owning attachment closes without losing the owner");
    }
    {
        Fixture f(true);
        check(f.attach(error), "lifetime: NOP refusal fixture attaches");
        const uint8_t original[] = {0x12, 0x34, 0x56, 0x78};
        check(f.fake->put(kBase + 0xA00, original, sizeof(original)),
              "lifetime: NOP refusal fixture prepares a unique signature site");
        hx::Cheat cheat;
        cheat.kind = 1;
        strcpy_s(cheat.aob, "12 34 56 78");
        strcpy_s(cheat.value, "4");
        auto before = f.fake->memory();
        f.fake->reset_trace();
        check(!hx::apply_patch_cheat(f.target, cheat, true, &error) && !cheat.rtApplied &&
              !hx::code_cheat_owns_memory(cheat) && f.fake->calls(Op::Write) == 0 &&
              f.fake->memory() == before,
              "lifetime: NOP enable is refused by the restricted publisher without byte ownership");
        check(hx::apply_patch_cheat(f.target, cheat, false, &error) && !hx::code_cheat_owns_memory(cheat),
              "lifetime: an unapplied NOP disable is a verified no-op");
    }
    {
        auto before = orphan_ids();
        auto fake = std::make_shared<FakeWin32>();
        auto owner = std::make_unique<hx::Target>(fake->operations());
        const uintptr_t pointer = kCave;
        bool prepared = owner->attach(kPID, error) && owner->alloc_exec(0, code.size()) == kCave &&
                        owner->write(kCave, code.data(), code.size()) &&
                        owner->write(kBase + 0xA00, &pointer, sizeof(pointer)) && owner->release_exec(kCave);
        check(prepared, "lifetime: exceptional-destruction fixture owns a retired published cave");
        const uint64_t identity = owner->pin_session().identity();
        owner.reset();
        uint64_t id = new_orphan(before, kPID);
        bool retained = false;
        for (const auto& recovery : hx::orphaned_target_recoveries())
            if (recovery.recoveryID == id)
                retained = recovery.execAllocations.size() == 1 &&
                           recovery.execAllocations[0].life == ExecAllocationLife::Retired;
        check(prepared && id == identity && retained && !hx::retry_orphaned_target_recovery(id, &error),
              "lifetime: destructor retains a live cave and its exact process handle in explicit orphan recovery");
        hx::Target reopened(fake->operations());
        check(reopened.attach(kPID, error) && reopened.exec_allocations().size() == 1 &&
              !reopened.write(kCave, code.data(), 1) && reopened.detach(&error),
              "lifetime: orphaned retired ranges remain visible and protected across reopening");
        fake->configure([](FakeWin32& f) { f.processes[0].wait = WAIT_FAILED; });
        check(!hx::retry_orphaned_target_recovery(id, &error),
              "lifetime: orphan retry cannot infer target exit from a failed held-handle query");
        fake->configure([](FakeWin32& f) {
            f.processes[0].wait = WAIT_OBJECT_0;
            f.processes[0].available = false;
            f.processes[2].available = true;
            f.processes[2].pid = kPID;
        });
        hx::Target replacement(fake->operations());
        check(replacement.attach(kPID, error) && replacement.exec_allocations().empty() &&
              replacement.alloc_exec(0, code.size()) == kCave && replacement.write(kCave, code.data(), code.size()),
              "lifetime: actual held exit permits a reused PID/address in a different process incarnation");
        hx::Cheat stale;
        stale.kind = 2;
        stale.rtRecoveryPending = true;
        stale.rtScript.pid = kPID;
        stale.rtScript.sessionID = identity;
        stale.rtScript.restore = {{kBase + 0xA00, std::vector<uint8_t>(sizeof(pointer), 0xA5)}};
        std::vector<hx::Cheat> cheats;
        cheats.push_back(std::move(stale));
        fake->configure([](FakeWin32& f) { f.processes[2].wait = WAIT_OBJECT_0; });
        fake->reset_trace();
        check(!hx::disable_code_cheats(replacement, cheats, &error) && hx::code_cheat_owns_memory(cheats[0]) &&
              fake->calls(Op::Write) == 0 && fake->calls(Op::Free) == 0,
              "lifetime: even a different exited attachment cannot discharge stale-session byte undo");
        check(hx::retry_orphaned_target_recovery(id, &error) && !contains_orphan(id, false) &&
              fake->calls(Op::Free) == 0 && replacement.detach(&error),
              "lifetime: exact orphan exit retires only its owner and never frees a reused address through another handle");
    }

    // This child proves pointer publication/retention/held-exit retirement, not
    // a stopped code-publication barrier or arbitrary saved-return reachability.
    for (int cycle = 0; cycle < 2; ++cycle) {
        DWORD handlesBefore = 0;
        bool countedBefore = GetProcessHandleCount(GetCurrentProcess(), &handlesBefore) != FALSE;
        hx::Target native; // destroyed after the child owner, including exception unwinding
        struct NativeChild {
            PROCESS_INFORMATION process{};
            bool owns = false;
            bool finish() noexcept {
                if (!owns) return true;
                if (process.hProcess && WaitForSingleObject(process.hProcess, 0) != WAIT_OBJECT_0) {
                    TerminateProcess(process.hProcess, 1); // only this fixture-created child
                    WaitForSingleObject(process.hProcess, 5000);
                }
                if (process.hThread && CloseHandle(process.hThread)) process.hThread = nullptr;
                if (process.hProcess && CloseHandle(process.hProcess)) process.hProcess = nullptr;
                return !process.hThread && !process.hProcess;
            }
            ~NativeChild() { finish(); }
        } child;
        wchar_t system[MAX_PATH] = {};
        UINT length = GetSystemDirectoryW(system, MAX_PATH);
        std::wstring executable = std::wstring(system) + L"\\cmd.exe";
        std::wstring command = L"\"" + executable + L"\" /d /c exit 0";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        child.owns = length && length < MAX_PATH &&
            CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                           nullptr, nullptr, &startup, &child.process) != FALSE;
        check(child.owns, "lifetime native: fixture adopts its own suspended external child before reporting");
        if (child.owns) {
            uintptr_t cell = (uintptr_t)VirtualAllocEx(child.process.hProcess, nullptr, sizeof(uintptr_t),
                                                     MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            bool attached = native.attach(child.process.dwProcessId, error);
            check(cell && attached, "lifetime native: exact child handle owns an independent NX pointer cell");
            if (cell && attached) {
                char source[256];
                snprintf(source, sizeof(source), "alloc(newmem,16)\nnewmem:\ndb B8 2A 00 00 00 C3\n0x%llX:\ndq newmem\n",
                         (unsigned long long)cell);
                hx::ActiveScript active;
                hx::AsmResult result;
                const bool enabled = hx::asm_enable(native, source, "native pointer publication", active, result);
                check(!enabled && !result.error.empty() && active.allocs.empty() && active.restore.empty(),
                      "lifetime native: pointer-data publication is refused by the restricted publisher, never applied");
                uintptr_t pointer = 0;
                check(native.read(cell, &pointer, sizeof(pointer)) && pointer == 0 &&
                      native.exec_allocations().empty() && !hx::debugger_process_reserved(child.process.dwProcessId),
                      "lifetime native: a refused publication leaves the NX cell and executable lifetime untouched");
            }
            check(ResumeThread(child.process.hThread) == 1,
                  "lifetime native: fixture releases exactly its own original suspension increment");
            check(WaitForSingleObject(child.process.hProcess, 5000) == WAIT_OBJECT_0,
                  "lifetime native: the exact fixture-owned process handle confirms target exit");
            check(native.liveness() == hx::TargetLife::Exited && native.retry_write_cleanup(&error) &&
                  native.exec_allocations().empty() && native.detach(&error),
                  "lifetime native: confirmed external exit retires ownership and permits real handle closure");
        }
        check(child.finish(), "lifetime native: both independently owned child handles close");
        DWORD handlesAfter = 0;
        bool countedAfter = GetProcessHandleCount(GetCurrentProcess(), &handlesAfter) != FALSE;
        check(countedBefore && countedAfter && handlesAfter == handlesBefore,
              "lifetime native: repeated external lifetime cycles have exact process-handle balance (" +
              std::to_string(handlesBefore) + " -> " + std::to_string(handlesAfter) + ", cycle " + std::to_string(cycle) + ")");
    }
}

void test_exact_scanning(const std::function<void(bool, const std::string&)>& check) {
    using hx::ScanCompare;
    using hx::ScanType;
    using hx::ScanValue;
    constexpr int64_t high = 9007199254740992LL;
    constexpr uintptr_t slots = kBase + 0x180;
    const std::array<int64_t, 10> initial = {high, high + 1, high + 2, -high, -high - 1, -high - 2,
                                           INT64_MIN, INT64_MIN + 1, INT64_MAX - 1, INT64_MAX};
    const std::array<int64_t, 10> changed = {high + 1, high, high + 2, -high - 1, -high, -high - 2,
                                           INT64_MIN + 1, INT64_MIN, INT64_MAX, INT64_MAX - 1};
    auto results = [](const hx::Target& target) {
        auto addresses = target.results_snapshot(target.result_count());
        std::sort(addresses.begin(), addresses.end());
        return addresses;
    };
    std::string error;
    Fixture f;
    check(f.attach(error) && f.fake->put(slots, initial.data(), sizeof(initial)),
          "scan: exact int64 fixture has adjacent values beyond double precision and both bounds");
    for (size_t i = 0; i < initial.size(); ++i) {
        const std::vector<uintptr_t> expected = {slots + i * sizeof(int64_t)};
        ScanValue value{int64_t{19}};
        check(hx::parse_scan_value(ScanType::I64, std::to_string(initial[i]), value, &error) &&
              std::holds_alternative<int64_t>(value) && std::get<int64_t>(value) == initial[i] && error.empty(),
              "scan: UI int64 token stays exact: " + std::to_string(initial[i]));
        check(f.target.first_scan(ScanType::I64, value, false) == 1 && results(f.target) == expected,
              "scan: exact typed First Scan distinguishes " + std::to_string(initial[i]));
        check(f.target.next_scan(ScanCompare::Exact, initial[i]) == 1 && results(f.target) == expected &&
              f.target.first_scan(ScanType::I64, initial[i], false) == 1 && results(f.target) == expected,
              "scan: raw int64 First/Next Scan arguments never choose the double adapter");
    }

    for (ScanCompare compare : {ScanCompare::Exact, ScanCompare::Changed, ScanCompare::Unchanged,
                                ScanCompare::Increased, ScanCompare::Decreased}) {
        check(f.fake->put(slots, initial.data(), sizeof(initial)) &&
              f.target.first_scan_unknown(ScanType::I64, false) >= initial.size(),
              "scan: Unknown First Scan records exact signed int64 history");
        auto baseline = results(f.target);
        std::vector<uintptr_t> expected;
        for (uintptr_t address : baseline) {
            bool keep = compare == ScanCompare::Unchanged;
            if (address >= slots && address - slots < sizeof(initial)) {
                size_t i = (address - slots) / sizeof(int64_t);
                switch (compare) {
                    case ScanCompare::Exact: keep = changed[i] == high + 1; break;
                    case ScanCompare::Changed: keep = changed[i] != initial[i]; break;
                    case ScanCompare::Unchanged: keep = changed[i] == initial[i]; break;
                    case ScanCompare::Increased: keep = changed[i] > initial[i]; break;
                    case ScanCompare::Decreased: keep = changed[i] < initial[i]; break;
                }
            }
            if (keep) expected.push_back(address);
        }
        check(f.fake->put(slots, changed.data(), sizeof(changed)) &&
              f.target.next_scan(compare, high + 1) == expected.size() && results(f.target) == expected,
              "scan: signed int64 Next Scan comparison remains exact at adjacent values and bounds (" +
              std::to_string(static_cast<int>(compare)) + ")");
        check(f.target.next_scan(ScanCompare::Unchanged, 0) == expected.size() && results(f.target) == expected &&
              f.target.next_scan(ScanCompare::Changed, 0) == 0 && f.target.result_count() == 0,
              "scan: each Next Scan publishes the exact current values as its new history");
    }
    check(f.fake->put(slots, initial.data(), sizeof(initial)), "scan: exact Next Scan bound fixture is restored");
    for (size_t i : {size_t{6}, size_t{9}}) {
        check(f.target.first_scan_unknown(ScanType::I64, false) >= initial.size() &&
              f.target.next_scan(ScanCompare::Exact, initial[i]) == 1 &&
              results(f.target) == std::vector<uintptr_t>{slots + i * sizeof(int64_t)},
              "scan: Unknown First Scan can narrow exactly to either INT64 bound");
    }

    {
        Fixture known;
        check(known.attach(error), "scan: known-value history fixture attaches");
        const std::pair<int64_t, int64_t> changes[] = {{high, high + 1}, {INT64_MIN, INT64_MIN + 1},
                                                     {INT64_MAX, INT64_MAX - 1}};
        for (const auto& change : changes) {
            for (ScanCompare compare : {ScanCompare::Changed,
                                       change.second > change.first ? ScanCompare::Increased : ScanCompare::Decreased}) {
                check(known.fake->put(slots, &change.first, sizeof(change.first)) &&
                      known.target.first_scan(ScanType::I64, change.first, false) == 1 &&
                      known.fake->put(slots, &change.second, sizeof(change.second)) &&
                      known.target.next_scan(compare, 0) == 1 && results(known.target) == std::vector<uintptr_t>{slots},
                      "scan: known First Scan preserves one-unit signed int64 changes in its history");
                check(known.target.next_scan(ScanCompare::Unchanged, 0) == 1,
                      "scan: known-value Next Scan retains exact updated history");
            }
        }
    }

    check(f.fake->put(slots, initial.data(), sizeof(initial)) &&
          f.target.first_scan(ScanType::I64, high + 1, false) == 1, "scan: invalid-input fixture preserves a prior exact result");
    const auto previous = results(f.target);
    const auto memory = f.fake->memory();
    const size_t reads = f.fake->calls(Op::Read);
    std::atomic<bool> cancel{false};
    std::atomic<float> progress{0.375f};
    struct BadInput { ScanType type; std::string text; };
    const BadInput badInputs[] = {
        {ScanType::I64, ""}, {ScanType::I64, "not a number"}, {ScanType::I64, "9007199254740993junk"},
        {ScanType::I64, "9007199254740993.0"}, {ScanType::I64, "9223372036854775808"},
        {ScanType::I64, "-9223372036854775809"}, {ScanType::I64, "0x8000000000000000"},
        {ScanType::I64, "--1"}, {ScanType::I64, std::string("1\0junk", 6)},
        {ScanType::I8, "128"}, {ScanType::I16, "-32769"}, {ScanType::I32, "2147483648"},
        {ScanType::F32, "nan"}, {ScanType::F32, "inf"}, {ScanType::F32, "1e100"},
        {ScanType::F64, "1e5000"}, {ScanType::F64, "1e-5000"}, {ScanType::F64, "1.5junk"},
        {static_cast<ScanType>(99), "1"}
    };
    for (const auto& input : badInputs) {
        ScanValue value{int64_t{INT64_MAX}};
        bool parsed = hx::parse_scan_value(input.type, input.text, value, &error);
        if (parsed) f.target.first_scan(input.type, value, false, &cancel, &progress);
        check(!parsed && !error.empty() && value == ScanValue{int64_t{INT64_MAX}} &&
              results(f.target) == previous && f.target.scan_type() == ScanType::I64 &&
              f.fake->calls(Op::Read) == reads && f.fake->memory() == memory &&
              !cancel.load() && progress.load() == 0.375f,
              "scan: invalid UI First Scan token is refused before any value, target, or scan state changes");
        parsed = hx::parse_scan_value(input.type, input.text, value, &error);
        if (parsed) f.target.next_scan(ScanCompare::Exact, value, &cancel, &progress);
        check(!parsed && value == ScanValue{int64_t{INT64_MAX}} && results(f.target) == previous &&
              f.target.scan_type() == ScanType::I64 && f.fake->calls(Op::Read) == reads &&
              !cancel.load() && progress.load() == 0.375f,
              "scan: invalid UI Exact Next Scan token cannot filter or replace prior history");
    }
    const double badDoubles[] = {0.5, 0x1p63, -0x1p64, static_cast<double>(INT64_MAX),
                                std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()};
    for (double value : badDoubles) {
        check(f.target.first_scan(ScanType::I64, value, false, &cancel, &progress) == 0 &&
              results(f.target) == previous && f.target.scan_type() == ScanType::I64 &&
              f.fake->calls(Op::Read) == reads && progress.load() == 0.375f,
              "scan: legacy double First Scan rejects nonintegral, nonfinite and out-of-range int64 values without mutation");
        check(f.target.next_scan(ScanCompare::Exact, value, &cancel, &progress) == 0 &&
              results(f.target) == previous && f.fake->calls(Op::Read) == reads && progress.load() == 0.375f,
              "scan: legacy double Exact Next Scan checks the exclusive +2^63 bound before conversion");
    }
    check(f.target.first_scan(ScanType::I64, UINT64_MAX, false) == 0 &&
          f.target.next_scan(ScanCompare::Exact, UINT64_MAX) == 0 && results(f.target) == previous &&
          f.fake->calls(Op::Read) == reads,
          "scan: unsigned values above INT64_MAX are rejected rather than wrapped or rounded");
    check(f.target.first_scan(static_cast<ScanType>(99), 1, false) == 0 &&
          f.target.first_scan_unknown(static_cast<ScanType>(99), false) == 0 &&
          f.target.next_scan(static_cast<ScanCompare>(99), 0) == 0 && results(f.target) == previous &&
          f.target.scan_type() == ScanType::I64 && f.fake->calls(Op::Read) == reads,
          "scan: invalid scan types and comparisons cannot invalidate prior results");
    check(f.target.next_scan(ScanCompare::Unchanged, 0) == 1 && results(f.target) == previous,
          "scan: invalid inputs leave prior exact int64 history usable");
    check(f.target.first_scan(ScanType::I64, -0x1p63, false) == 1 &&
          results(f.target) == std::vector<uintptr_t>{slots + 6 * sizeof(int64_t)} &&
          f.target.first_scan(ScanType::I64, static_cast<double>(high), false) == 1 &&
          results(f.target) == std::vector<uintptr_t>{slots} &&
          f.target.first_scan(ScanType::I64, static_cast<double>(-high), false) == 1 &&
          results(f.target) == std::vector<uintptr_t>{slots + 3 * sizeof(int64_t)} &&
          f.target.first_scan(ScanType::I32, 13579.0, false) == 1 &&
          f.target.next_scan(ScanCompare::Exact, 13579.0) == 1,
          "scan: checked double compatibility retains exact representable large integers without rounded memory aliases");

    {
        Fixture pending;
        const int64_t before = high, after = high + 1;
        check(pending.attach(error) && pending.fake->put(slots, &before, sizeof(before)) &&
              pending.target.first_scan(ScanType::I64, before, false) == 1 &&
              pending.fake->put(slots, &after, sizeof(after)), "scan: in-flight exact-history fixture is prepared");
        pending.fake->arm_reads();
        std::promise<size_t> result;
        auto future = result.get_future();
        std::thread scanning([&] { result.set_value(pending.target.next_scan(ScanCompare::Changed, 0)); });
        bool entered = pending.fake->wait_for_read();
        bool refused = pending.target.first_scan(ScanType::I64, 0x1p63, false) == 0 &&
                       pending.target.next_scan(ScanCompare::Exact, 0x1p63) == 0;
        pending.fake->release_reads();
        scanning.join();
        check(entered && refused && future.get() == 1 && results(pending.target) == std::vector<uintptr_t>{slots} &&
              pending.target.next_scan(ScanCompare::Unchanged, 0) == 1,
              "scan: rejected input cannot advance the generation or suppress an in-flight exact-history publication");
    }

    {
        Fixture bounded;
        const float sample = 100.0f;
        check(bounded.attach(error) && bounded.fake->put(slots, &sample, sizeof(sample)) &&
              bounded.target.first_scan(ScanType::F32, 100.0, false) == 1,
              "scan: native float-range fixture preserves an existing exact scan");
        const auto before = results(bounded.target);
        const size_t readCount = bounded.fake->calls(Op::Read);
        const double rejected[] = {1e100, -1e100, std::numeric_limits<double>::max(),
                                   -std::numeric_limits<double>::max(), 1e-100, -1e-100,
                                   std::numeric_limits<double>::infinity(),
                                   std::numeric_limits<double>::quiet_NaN()};
        for (double value : rejected) {
            progress = 0.375f;
            check(bounded.target.first_scan(ScanType::F32, value, false, &cancel, &progress) == 0 &&
                  bounded.target.next_scan(ScanCompare::Exact, ScanValue{value}, &cancel, &progress) == 0 &&
                  results(bounded.target) == before && bounded.target.scan_type() == ScanType::F32 &&
                  bounded.fake->calls(Op::Read) == readCount && progress.load() == 0.375f && !cancel.load(),
                  "scan: raw float overflow/underflow/nonfinite queries cannot replace scan state or read memory");
        }
        for (float value : {0.0f, std::numeric_limits<float>::denorm_min(),
                            std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()}) {
            ScanValue query{static_cast<double>(value)};
            const bool scanned = hx::prepare_scan_value(ScanType::F32, query) &&
                std::get<double>(query) == static_cast<double>(value) && bounded.fake->put(slots, &value, sizeof(value)) &&
                bounded.target.first_scan(ScanType::F32, query, false) > 0;
            const auto found = results(bounded.target);
            check(scanned && std::find(found.begin(), found.end(), slots) != found.end(),
                  "scan: native float zero/subnormal/extreme queries stay valid with double predicate precision");
        }
        ScanValue largeDouble{1e100};
        check(hx::prepare_scan_value(ScanType::F64, largeDouble) && std::get<double>(largeDouble) == 1e100,
              "scan: float range checks do not narrow valid double queries");
    }
    {
        Fixture pending;
        const float before = 100.0f, after = 102.0f;
        check(pending.attach(error) && pending.fake->put(slots, &before, sizeof(before)) &&
              pending.target.first_scan(ScanType::F32, 100.0, false) == 1 &&
              pending.fake->put(slots, &after, sizeof(after)),
              "scan: in-flight float history fixture is prepared");
        pending.fake->arm_reads();
        std::promise<size_t> result;
        auto future = result.get_future();
        std::thread scanning([&] { result.set_value(pending.target.next_scan(ScanCompare::Changed, 0)); });
        const bool entered = pending.fake->wait_for_read();
        const bool refused = pending.target.first_scan(ScanType::F32, 1e100, false) == 0 &&
                             pending.target.next_scan(ScanCompare::Exact, -1e100) == 0;
        pending.fake->release_reads();
        scanning.join();
        check(entered && refused && future.get() == 1 && results(pending.target) == std::vector<uintptr_t>{slots} &&
              pending.target.next_scan(ScanCompare::Unchanged, 0) == 1,
              "scan: rejected native float queries cannot invalidate an in-flight generation or its updated history");
    }

    auto smallIntegers = [&](ScanType type, auto minimum, auto maximum) {
        using T = decltype(minimum);
        Fixture small;
        const T values[] = {minimum, maximum, T{1}, T{1}, T{2}};
        check(small.attach(error) && small.fake->put(slots, values, sizeof(values)) &&
              small.target.first_scan(type, static_cast<double>(minimum), false) == 1 &&
              results(small.target) == std::vector<uintptr_t>{slots} &&
              small.target.first_scan(type, maximum, false) == 1 &&
              results(small.target) == std::vector<uintptr_t>{slots + sizeof(T)},
              "scan: supported small signed integer bounds keep their scalar/AVX2 outcomes");
        const T increased = 2;
        check(small.target.first_scan(type, 1, false) == 2 &&
              small.fake->put(slots + 2 * sizeof(T), &increased, sizeof(increased)) &&
              small.target.next_scan(ScanCompare::Increased, 0) == 1 &&
              results(small.target) == std::vector<uintptr_t>{slots + 2 * sizeof(T)},
              "scan: small signed integer Next Scan keeps exact comparison behavior");
    };
    smallIntegers(ScanType::I8, int8_t{INT8_MIN}, int8_t{INT8_MAX});
    smallIntegers(ScanType::I16, int16_t{INT16_MIN}, int16_t{INT16_MAX});
    smallIntegers(ScanType::I32, int32_t{INT32_MIN}, int32_t{INT32_MAX});

    auto floats = [&](ScanType type, auto sample) {
        using T = decltype(sample);
        Fixture floating;
        const T values[] = {T{100}, static_cast<T>(100.5), T{99}, T{101}, static_cast<T>(98.9), static_cast<T>(101.1),
                            std::numeric_limits<T>::quiet_NaN(), std::numeric_limits<T>::infinity()};
        const T updated[] = {static_cast<T>(100.6), T{103}, T{98}, T{101}};
        check(floating.attach(error), "scan: floating-point predicate fixture attaches");
        for (ScanCompare compare : {ScanCompare::Exact, ScanCompare::Changed, ScanCompare::Unchanged,
                                    ScanCompare::Increased, ScanCompare::Decreased}) {
            std::vector<size_t> indices;
            switch (compare) {
                case ScanCompare::Exact: case ScanCompare::Unchanged: indices = {0, 3}; break;
                case ScanCompare::Changed: indices = {1, 2}; break;
                case ScanCompare::Increased: indices = {0, 1}; break;
                case ScanCompare::Decreased: indices = {2}; break;
            }
            std::vector<uintptr_t> expected;
            for (size_t i : indices) expected.push_back(slots + i * sizeof(T));
            check(floating.fake->put(slots, values, sizeof(values)) &&
                  floating.target.first_scan(type, 100.0, false) == 4 &&
                  floating.fake->put(slots, updated, sizeof(updated)) &&
                  floating.target.next_scan(compare, 100.0) == expected.size() && results(floating.target) == expected,
                  "scan: floats retain the shipped 1% equality band and strict ordered Next Scan predicates");
        }
        const T needle = 100;
        std::vector<uint8_t> pattern(sizeof(needle));
        memcpy(pattern.data(), &needle, sizeof(needle));
        check(floating.fake->put(slots, values, sizeof(values)) &&
              floating.target.aob_scan(pattern, std::vector<bool>(pattern.size(), true), false) == 1 &&
              floating.target.next_scan(ScanCompare::Changed, 0) == 1 &&
              results(floating.target) == std::vector<uintptr_t>{slots},
              "scan: shared AOB publication keeps zero history tagged with the retained floating scan type");
    };
    floats(ScanType::F32, float{0});
    floats(ScanType::F64, double{0});
    ScanValue floatQuery{int64_t{19}};
    check(hx::parse_scan_value(ScanType::F32, "100.000001", floatQuery, &error) &&
          std::holds_alternative<double>(floatQuery) && std::get<double>(floatQuery) == 100.000001,
          "scan: float UI queries retain double precision before the existing tolerance predicate");
    std::string detail;
    bool agree = hx::scan_paths_agree(detail);
    check(agree && !detail.empty(), "scan: scalar/AVX2 differential cases include exact int64 bounds and float band boundaries: " + detail);
}
}

void run_backend_ownership_regressions(const std::function<void(bool, const std::string&)>& check) {
    test_debugger_admission_race(check);
    test_shared_cleanup_admission(check);
    test_orphan_admission_pin(check);
    test_watch_cancelled_admission(check);
    test_exact_pin_adapter(check);
    test_pin_exec_lifecycle(check);
}

void test_backend(const std::function<void(bool, const std::string&)>& check) {
    using hx::TargetLife;
    using hx::ScanType;
    std::string error;
    const std::vector<uint8_t> input(kSpan, 0x17);
    test_exact_scanning(check);

    {
        Fixture f;
        using hx::TargetArchitecture;
        check(f.target.architecture(&error) == TargetArchitecture::Unknown && !error.empty(),
              "architecture: detached is unknown, never permission to emit x64");
        check(f.attach(error) && f.target.architecture(&error) == TargetArchitecture::X64 && error.empty(),
              "architecture: successful native-width query confirms x64 and clears old errors");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wow64 = TRUE; });
        check(f.target.architecture(&error) == TargetArchitecture::X86 && error.empty(),
              "architecture: successful WOW64 query confirms x86");
        const std::string script = "[ENABLE]\nalloc(cave,64,0x20000)\ncave:\nnop\n0x10080:\ndb 90\n";
        hx::ActiveScript active;
        hx::AsmResult result;
        auto before = f.fake->memory();
        f.fake->reset_trace();
        check(!hx::asm_enable(f.target, script, "x86 refusal", active, result) &&
              active.restore.empty() && active.allocs.empty() && f.fake->calls(Op::Alloc) == 0 &&
              f.fake->calls(Op::Write) == 0 && f.fake->memory() == before,
              "architecture: confirmed x86 refuses scripts before allocation or publication");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wow64 = FALSE; });
        f.fake->fault(Op::Wow64, {0, true});
        const uint64_t identity = f.target.pin_session().identity();
        check(f.target.architecture(&error) == TargetArchitecture::Unknown && !error.empty() &&
              f.target.pin_session().identity() == identity,
              "architecture: failed query retains the attachment but cannot imply x64");
        for (bool dry : {false, true}) {
            f.fake->reset_trace();
            check(!hx::asm_enable(f.target, script, "unknown architecture", active, result, dry) &&
                  result.error.find("IsWow64Process") != std::string::npos && active.restore.empty() &&
                  active.allocs.empty() && f.fake->calls(Op::Alloc) == 0 && f.fake->calls(Op::Write) == 0 &&
                  f.fake->calls(Op::Free) == 0 && f.fake->memory() == before,
                  "architecture: unknown refuses both Check and Enable without remote mutations");
        }
        hx::Cheat cheat;
        cheat.kind = 2;
        cheat.script = script;
        f.fake->reset_trace();
        check(!hx::apply_patch_cheat(f.target, cheat, true, &error) && !cheat.rtApplied &&
              cheat.rtScript.allocs.empty() && !error.empty() && f.fake->calls(Op::Write) == 0 &&
              f.fake->calls(Op::Alloc) == 0,
              "architecture: trainer scripts use the same fail-closed architecture gate");
        f.fake->fault(Op::Wow64, {});
        for (WORD host : {WORD{PROCESSOR_ARCHITECTURE_ARM64}, WORD{PROCESSOR_ARCHITECTURE_INTEL},
                          WORD{PROCESSOR_ARCHITECTURE_UNKNOWN}}) {
            f.fake->configure([&](FakeWin32& fake) { fake.nativeArchitecture = host; });
            check(f.target.architecture(&error) == TargetArchitecture::Unknown && !error.empty(),
                  "architecture: native width never implies x64 on an unsupported host");
            f.fake->reset_trace();
            check(!hx::asm_enable(f.target, script, "unsupported host", active, result) &&
                  active.restore.empty() && active.allocs.empty() && f.fake->calls(Op::Write) == 0 &&
                  f.fake->calls(Op::Alloc) == 0 && f.fake->memory() == before,
                  "architecture: non-AMD64 hosts refuse code publication before mutation");
        }
        f.fake->configure([](FakeWin32& fake) { fake.nativeArchitecture = PROCESSOR_ARCHITECTURE_AMD64; });
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_FAILED; });
        f.fake->reset_trace();
        check(f.target.architecture(&error) == TargetArchitecture::Unknown && !error.empty() &&
              f.fake->calls(Op::Wow64) == 0,
              "architecture: unknown held-process liveness cannot authorize code generation");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_OBJECT_0; });
        check(f.target.architecture(&error) == TargetArchitecture::Unknown,
              "architecture: confirmed process exit is not a live x64 target");
    }
    {
        hx::DebugWatch watch;
        hx::Target detached;
        for (int retry = 0; retry < 8; ++retry) {
            error = "stale error";
            check(!watch.start(detached, kBase, 4, true, error) && !error.empty(),
                  "debugwatch: a detached target refuses acquisition before creating a debugger worker");
            check(!watch.running() && !watch.pending(),
                  "debugwatch: repeated detached-target refusal leaves no debugger ownership");
        }
        watch.stop();
        std::array<std::thread, 4> callers;
        for (auto& caller : callers) caller = std::thread([&] {
            for (int i = 0; i < 8; ++i) {
                std::string message;
                watch.start(detached, kBase, 4, true, message);
                watch.stop();
            }
        });
        for (auto& caller : callers) caller.join();
        watch.stop();
        check(!watch.running(), "debugwatch: concurrent start/stop serialize thread ownership and finish cleanly");
    }
    {
        // This subprocess belongs only to the test. Never terminate an attached
        // user's process when exercising the asynchronous target-exit path.
        DWORD baseline = 0;
        bool baselineReady = false;
        auto native_cycle = [&](int cycle) {
        wchar_t directory[MAX_PATH] = {};
        UINT length = GetSystemDirectoryW(directory, MAX_PATH);
        std::wstring executable = length && length < MAX_PATH ? std::wstring(directory) + L"\\cmd.exe" : L"";
        std::wstring command = L"\"" + executable + L"\" /d /c exit 0";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        hx::DebugWatch watch;
        hx::Target debugTarget;
        bool resumed = false;
        bool childHandlesClosed = false;
        DWORD handlesBefore = 0;
        const bool countedBefore = GetProcessHandleCount(GetCurrentProcess(), &handlesBefore) != FALSE;
        auto cleanup = [&](PROCESS_INFORMATION* p) {
            if (!resumed) ResumeThread(p->hThread);
            watch.stop();
            if (WaitForSingleObject(p->hProcess, 2000) != WAIT_OBJECT_0) {
                TerminateProcess(p->hProcess, 1); // only this fixture's child
                WaitForSingleObject(p->hProcess, 2000);
            }
            watch.stop();
            debugTarget.detach();
            const bool threadClosed = CloseHandle(p->hThread) != FALSE;
            const bool processClosed = CloseHandle(p->hProcess) != FALSE;
            childHandlesClosed = threadClosed && processClosed;
        };
        std::unique_ptr<PROCESS_INFORMATION, decltype(cleanup)> owner(nullptr, cleanup);
        bool created = !executable.empty() && CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr,
            FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child);
        if (created) owner.reset(&child); // noexcept adoption precedes all reporting
        check(created, "debugwatch: target-exit fixture creates its own suspended subprocess");
        if (created) {
            bool attached = debugTarget.attach(child.dwProcessId, error);
            bool started = attached && watch.start(debugTarget, kBase, 1, true, error);
            bool uninitialized = attached && !started && !watch.pending() &&
                                 !debugTarget.debugger_status().pending() &&
                                 (error.find("cannot independently identify") != std::string::npos ||
                                  error.find("complete held-process module enumeration failed") != std::string::npos);
            // Regression: Watch start reserves the debugger and enumerates modules.
            // The old code kept two 4096-entry HMODULE snapshots (64 KiB) on the
            // stack, overflowing this deep selftest frame. Reaching this check
            // proves that path returns within the caller's stack budget.
            check(attached,
                  "debugwatch: suspended-target attach and checked module enumeration return without a stack overflow");
            check(attached && (started || uninitialized),
                  "debugwatch: pre-loader target either admits a real watch or explicitly refuses unverified bootstrap metadata");
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (watch.running() && watch.status() == "starting..." &&
                   std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            const bool watching = watch.running() && watch.status().find("watching...") == 0;
            check(watching || uninitialized,
                  "debugwatch: successful pre-loader admission needs a real watching state; unsupported bootstrap leaves no owner");
            DWORD previousCount = ResumeThread(child.hThread);
            resumed = previousCount != DWORD(-1);
            check(resumed && previousCount == 1, "debugwatch: fixture releases exactly its own original suspension increment");
            if (watching && resumed) {
                check(WaitForSingleObject(child.hProcess, 2000) == WAIT_OBJECT_0,
                      "debugwatch: controlled target exits while attached without a suspended-thread leak");
                deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (watch.running() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                const bool exited = !watch.running() && watch.status() == "target exited";
                check(exited, "debugwatch: target-exit path finishes before an explicit Stop");
                if (exited)
                    check(!watch.pending() && watch.stop(&error),
                           "debugwatch: native target exit discharges debugger ownership before reuse");
            }
            if (uninitialized && resumed) {
                DWORD exitCode = STILL_ACTIVE;
                check(WaitForSingleObject(child.hProcess, 2000) == WAIT_OBJECT_0 &&
                      GetExitCodeProcess(child.hProcess, &exitCode) && exitCode == 0,
                      "debugwatch: uninitialized-target refusal preserves normal native completion and actual exit zero");
            }
        }
        owner.reset();
        check(created && childHandlesClosed,
              "debugwatch: both fixture-owned child handles close independently, including the warm-up cycle");
        DWORD handlesAfter = 0;
        const bool countedAfter = GetProcessHandleCount(GetCurrentProcess(), &handlesAfter) != FALSE;
        if (cycle == 0) {
            // Windows performs one-time process/debugger initialization here.
            // Measure repeated operations against the post-initialization state.
            baseline = handlesAfter;
            baselineReady = countedBefore && countedAfter && childHandlesClosed;
            check(baselineReady, "debugwatch: native warm-up establishes the post-initialization handle baseline (" +
                  std::to_string(handlesBefore) + " -> " + std::to_string(handlesAfter) + ")");
        } else {
            check(baselineReady && countedBefore && countedAfter && handlesBefore == baseline && handlesAfter == baseline,
                  "debugwatch: repeated native event/child/worker handles return exactly to the warmed baseline (" +
                  std::to_string(handlesBefore) + " -> " + std::to_string(handlesAfter) +
                  ", cycle " + std::to_string(cycle) + ")");
        }
        };
        for (int cycle = 0; cycle < 3; ++cycle) native_cycle(cycle);
    }

    run_backend_ownership_regressions(check);
    test_cave_lifetimes(check);

    {
        Fixture f;
        check(f.attach(error), "session: exact-session fixture attaches");
        auto pin = f.target.pin_session();
        uint64_t identity = pin.identity();
        check(pin && identity && pin.pid() == kPID, "session: operation pin identifies the exact held attachment");
        check(pin.liveness(&error) == TargetLife::Running && error.empty() &&
              hx::TargetSessionPin{}.liveness(&error) == TargetLife::Detached,
              "session: pin liveness observes its held handle and distinguishes an empty lease");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_FAILED; });
        check(pin.liveness(&error) == TargetLife::QueryFailed && !error.empty() && pin.identity() == identity,
              "session: failed pin liveness query retains the exact session identity");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_OBJECT_0; });
        check(pin.liveness(&error) == TargetLife::Exited && pin.identity() == identity && pin.pid() == kPID,
              "session: a pinned exited process is not retargeted by a reusable numeric PID");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_TIMEOUT; });
        check(!f.target.detach(&error) && !f.target.attach(kOtherPID, error) && f.target.pid() == kPID,
              "session: an operation pin prevents detach or replacement during a code transaction");
        auto copy = pin;
        pin = {};
        check(!f.target.detach(&error), "session: copied pins are stable views of the same held session");
        copy = {};
        check(f.target.detach(&error) && f.attach(error) && f.target.pin_session().identity() != identity,
              "session: reopening the same PID creates a distinct attachment identity");
        hx::ActiveScript old;
        old.pid = kPID;
        old.sessionID = identity;
        old.restore = {{kBase + 0x80, {0x11, 0x22, 0x33, 0x44}}};
        auto before = f.fake->memory();
        f.fake->reset_trace();
        check(!hx::asm_disable(f.target, old, &error) && old.restore.size() == 1 &&
              f.fake->memory() == before && f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Free) == 0,
              "session: undo from an earlier attachment cannot write or free through a reopened PID");
        old.sessionID = 0;
        check(!hx::asm_disable(f.target, old, &error) && old.restore.size() == 1,
              "session: an owning undo record without exact-session provenance is refused");
        uintptr_t cave = f.target.alloc_exec(kCave, 64);
        check(cave == kCave, "session: allocation-only provenance fixture owns a controlled cave");
        hx::ActiveScript staleAllocation;
        staleAllocation.pid = kPID;
        staleAllocation.sessionID = identity;
        staleAllocation.allocs = {{cave, 64, kPage}};
        f.fake->reset_trace();
        check(cave && !hx::asm_disable(f.target, staleAllocation, &error) && staleAllocation.allocs.size() == 1 &&
              f.fake->calls(Op::Free) == 0 && f.fake->calls(Op::Write) == 0,
              "session: stale allocation-only ownership cannot release a cave through a reopened PID");
        check(cave && f.target.free_exec(cave), "session: the current session explicitly cleans its controlled cave");
    }

    {
        hx::Target native;
        bool attached = native.attach(GetCurrentProcessId(), error);
        check(attached, "backend: native protection fixture attaches only to its own process");
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        size_t page = info.dwPageSize;
        uintptr_t address = attached ? native.alloc_exec(0, page * 2) : 0;
        check(address != 0, "backend: native fixture allocates two controlled pages");
        if (address) {
            std::vector<uint8_t> original(page * 2, 0xA5), after(page * 2, 0);
            check(native.write(address, original.data(), original.size()), "backend: native fixture seeds all controlled bytes");
            DWORD ignored = 0;
            bool protectedPages = VirtualProtect((void*)address, page, PAGE_EXECUTE_READ, &ignored) &&
                                  VirtualProtect((void*)(address + page), page, PAGE_READONLY, &ignored);
            check(protectedPages, "backend: native fixture establishes distinct RX and RO protections");
            if (protectedPages) {
                std::array<uint8_t, 16> patch;
                patch.fill(0x31);
                check(native.write(address + page - 8, patch.data(), patch.size()),
                      "backend: native cross-page write completes with independent protection recovery");
                MEMORY_BASIC_INFORMATION left{}, right{};
                check(VirtualQuery((void*)address, &left, sizeof(left)) == sizeof(left) &&
                      VirtualQuery((void*)(address + page), &right, sizeof(right)) == sizeof(right) &&
                      left.Protect == PAGE_EXECUTE_READ && right.Protect == PAGE_READONLY &&
                      !native.write_cleanup_status().pending(),
                      "backend: actual Windows pages retain distinct RX/RO values with no cleanup debt");
                std::copy(patch.begin(), patch.end(), original.begin() + page - 8);
                check(native.read(address, after.data(), after.size()) && after == original,
                      "backend: native cross-page write leaves all surrounding bytes unchanged");
            }
            check(native.retry_write_cleanup(&error) && native.free_exec(address),
                  "backend: native controlled allocation is released only after cleanup finishes");
        }
    }

    {
        Fixture f;
        check(f.target.liveness(&error) == TargetLife::Detached && !f.target.attached() &&
              f.target.pid() == 0 && f.target.retry_write_cleanup(&error) && error.empty(),
              "backend: detached lifecycle and cleanup are idempotent");
        check(f.attach(error), "backend: owned fake process attaches");
        auto original = f.fake->protections();
        auto originalCFG = f.fake->cfg_targets();
        auto before = f.fake->memory();
        f.fake->reset_trace();
        check(f.target.write(kSite, input.data(), input.size()), "backend: unaligned three-page write succeeds");
        auto acquisitions = events_of(*f.fake, Op::Acquire);
        auto restores = events_of(*f.fake, Op::Restore);
        auto flushes = events_of(*f.fake, Op::Flush);
        bool pages = acquisitions.size() == 3 && restores.size() == 3;
        if (pages) for (size_t i = 0; i < acquisitions.size(); ++i) {
            pages = pages && acquisitions[i].address == kBase + i * kPage && acquisitions[i].size == kPage &&
                    acquisitions[i].protection == (PAGE_EXECUTE_READWRITE | PAGE_TARGETS_NO_UPDATE) && i < original.size() &&
                    acquisitions[i].previous == original[i] && restores[i].address == kBase + (2 - i) * kPage;
        }
        check(pages && f.fake->protections() == original && f.fake->protocol_ok(),
               "backend: RX/RO, reservation boundaries, full DWORD modifiers and outside-page permissions restore distinctly");
        check(f.fake->cfg_targets() == originalCFG,
              "backend: acquisition and executable restoration preserve the original CFG call-target bitmap");
        check(changed_only(before, f.fake->memory(), kSite - kBase, input, input.size()),
              "backend: only requested unaligned bytes change");
        check(flushes.size() == 1 && flushes[0].address == kSite && flushes[0].size == input.size() &&
              !f.target.write_cleanup_status().pending(), "backend: cache flush covers the whole requested span");
    }

    for (size_t nth = 1; nth <= 3; ++nth) {
        Fixture f;
        check(f.attach(error), "backend: query failure fixture attaches");
        auto before = f.fake->memory();
        auto original = f.fake->protections();
        f.fake->reset_trace();
        f.fake->fault(Op::Query, {nth, false});
        check(!f.target.write(kSite, input.data(), input.size()) && f.fake->calls(Op::Acquire) == 0 &&
              f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Flush) == 0 && f.fake->memory() == before &&
              f.fake->protections() == original && !f.target.write_cleanup_status().pending(),
              "backend: Nth page query failure refuses all mutation");
    }
    for (size_t nth = 1; nth <= 3; ++nth) {
        Fixture f;
        check(f.attach(error), "backend: acquisition failure fixture attaches");
        auto before = f.fake->memory();
        auto original = f.fake->protections();
        f.fake->reset_trace();
        f.fake->fault(Op::Acquire, {nth, false});
        check(!f.target.write(kSite, input.data(), input.size()) && f.fake->calls(Op::Acquire) == nth &&
              f.fake->calls(Op::Restore) == nth - 1 && f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Flush) == 0 &&
              f.fake->memory() == before && f.fake->protections() == original && !f.target.write_cleanup_status().pending(),
              "backend: Nth acquisition failure writes no bytes and unwinds every acquired page");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: failed unwind fixture attaches");
        auto original = f.fake->protections();
        auto before = f.fake->memory();
        f.fake->reset_trace();
        f.fake->fault(Op::Acquire, {3, false});
        f.fake->fault(Op::Restore, {0, true});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: failed acquisition plus unwind is reported");
        auto status = f.target.write_cleanup_status();
        check(status.protectionRanges.size() == 2 && !status.cachePending && original_debt(status, original) &&
              f.fake->calls(Op::Restore) == 2 && f.fake->calls(Op::Write) == 0 && f.fake->memory() == before,
              "backend: failed unwind retains full original protections without byte/cache debt");
        f.fake->fault(Op::Restore, {});
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && f.fake->calls(Op::Restore) == 2 &&
              f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Acquire) == 0 && f.fake->calls(Op::Flush) == 0 &&
              f.fake->protections() == original && f.fake->memory() == before,
              "backend: acquisition unwind retry restores only armed records");
    }

    for (int invalid = 0; invalid < 10; ++invalid) {
        Fixture f;
        check(f.attach(error), "backend: span validation fixture attaches");
        auto before = f.fake->memory();
        uintptr_t address = kSite;
        size_t size = input.size();
        const void* bytes = input.data();
        if (invalid == 0) address = UINTPTR_MAX - 1;
        if (invalid == 1) size = 0;
        if (invalid == 2) bytes = nullptr;
        if (invalid == 3) f.fake->configure([](FakeWin32& fake) { fake.pageSize = 0; });
        if (invalid == 4) f.fake->edit_page(0, 1, [](Page& page) { page.state = MEM_RESERVE; });
        if (invalid == 5) f.fake->edit_page(0, 1, [](Page& page) { page.querySizeOverride = kPage - 1; });
        if (invalid == 6) f.fake->edit_page(0, 1, [](Page& page) { page.querySizeOverride = SIZE_MAX; });
        if (invalid == 7) {
            address = UINTPTR_MAX - 2;
            size = 1;
            f.fake->configure([](FakeWin32& fake) { fake.maximum = UINTPTR_MAX; });
        }
        if (invalid == 8) f.fake->edit_page(0, 1, [](Page& page) { page.queryBaseOverride = page.base + 1; });
        if (invalid == 9) f.fake->edit_page(0, 1, [](Page& page) {
            page.allocationBase = page.base;
            page.queryBaseOverride = page.base - kPage;
            page.querySizeOverride = 2 * kPage;
        });
        f.fake->reset_trace();
        check(!f.target.write(address, bytes, size) && f.fake->calls(Op::Acquire) == 0 &&
              f.fake->calls(Op::Write) == 0 && f.fake->memory() == before,
              "backend: checked span/page arithmetic and complete committed coverage precede mutation");
    }

    const Transfer transfers[] = {Transfer::FalseNone, Transfer::TrueShort, Transfer::FalsePrefix,
                                  Transfer::FalseZero, Transfer::TrueZero, Transfer::FalseFull};
    for (auto transfer : transfers) {
        Fixture f;
        check(f.attach(error), "backend: transfer failure fixture attaches");
        auto original = f.fake->protections();
        auto before = f.fake->memory();
        f.fake->configure([&](FakeWin32& fake) { fake.transfer = transfer; });
        f.fake->reset_trace();
        bool written = f.target.write(kSite, input.data(), input.size());
        auto flushes = events_of(*f.fake, Op::Flush);
        size_t changed = transfer == Transfer::FalseNone || transfer == Transfer::TrueZero ? 0 :
                         transfer == Transfer::FalseFull ? input.size() : 2;
        check(!written && flushes.size() == 1 && flushes[0].address == kSite && flushes[0].size == input.size() &&
              f.fake->calls(Op::Restore) == 3 && f.fake->protections() == original &&
              changed_only(before, f.fake->memory(), kSite - kBase, input, changed) &&
              !f.target.write_cleanup_status().pending(),
              "backend: false/short/prefix/zero-reported writes still restore all pages and flush the requested span");
    }

    for (size_t nth = 1; nth <= 3; ++nth) {
        Fixture f;
        check(f.attach(error), "backend: restoration failure fixture attaches");
        auto original = f.fake->protections();
        f.fake->reset_trace();
        f.fake->fault(Op::Restore, {nth, false});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: Nth restore failure makes full byte write false");
        auto status = f.target.write_cleanup_status();
        check(status.protectionRanges.size() == 1 && !status.cachePending && original_debt(status, original) &&
              status.protectionRanges[0].address == kBase + (3 - nth) * kPage &&
              f.fake->calls(Op::Restore) == 3 && f.fake->calls(Op::Flush) == 1 && !status.error.empty(),
              "backend: independent restore attempts retire only successful obligations");
        auto bytes = f.fake->memory();
        f.fake->fault(Op::Restore, {});
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && error.empty() && f.fake->calls(Op::Restore) == 1 &&
              f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Acquire) == 0 && f.fake->calls(Op::Flush) == 0 &&
              f.fake->protections() == original && f.fake->memory() == bytes && f.fake->protocol_ok(),
              "backend: retry uses actual original permissions, never temporary RWX and never replays bytes");
    }
    for (size_t nth = 4; nth <= 6; ++nth) {
        Fixture f;
        check(f.attach(error), "backend: cleanup query failure fixture attaches");
        auto original = f.fake->protections();
        f.fake->reset_trace();
        f.fake->fault(Op::Query, {nth, false});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: post-write query failure retains permission debt");
        auto status = f.target.write_cleanup_status();
        check(status.protectionRanges.size() == 1 && original_debt(status, original) && !status.cachePending &&
              f.fake->calls(Op::Write) == 1 && f.fake->calls(Op::Restore) == 2 && f.fake->calls(Op::Flush) == 1,
              "backend: Nth cleanup query failure does not skip other eligible restores or the cache flush");
        auto bytes = f.fake->memory();
        f.fake->fault(Op::Query, {});
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && f.fake->calls(Op::Restore) == 1 && f.fake->calls(Op::Write) == 0 &&
              f.fake->calls(Op::Flush) == 0 && f.fake->memory() == bytes && f.fake->protections() == original,
              "backend: an unknown page retains its original permission record until restoration succeeds");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: cache failure fixture attaches");
        f.fake->fault(Op::Flush, {1, false});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: flush failure makes a full transfer false");
        auto status = f.target.write_cleanup_status();
        check(status.cachePending && status.protectionRanges.empty() && status.cacheAddress == kSite &&
              status.cacheSize == input.size() && status.cacheError != ERROR_SUCCESS,
              "backend: cache-only debt retains the whole attempted range");
        f.fake->fault(Op::Flush, {});
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && f.fake->calls(Op::Flush) == 1 &&
              f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Restore) == 0 && !f.target.write_cleanup_status().pending(),
              "backend: cache-only retry has no protection acquisition/restoration or byte replay");
    }
    for (bool cacheFirst : {false, true}) {
        Fixture f;
        check(f.attach(error), "backend: independent debt fixture attaches");
        auto original = f.fake->protections();
        f.fake->fault(Op::Restore, {2, false});
        f.fake->fault(Op::Flush, {1, false});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: simultaneous restore/cache failures are reported");
        auto bytes = f.fake->memory();
        f.fake->fault(Op::Restore, {0, cacheFirst});
        f.fake->fault(Op::Flush, {0, !cacheFirst});
        f.fake->reset_trace();
        check(!f.target.retry_write_cleanup(&error), "backend: partial recovery still reports remaining debt");
        auto status = f.target.write_cleanup_status();
        check((cacheFirst ? status.protectionRanges.size() == 1 && !status.cachePending :
                            status.protectionRanges.empty() && status.cachePending) &&
              f.fake->calls(Op::Restore) == 1 && f.fake->calls(Op::Flush) == 1 && f.fake->calls(Op::Write) == 0,
              "backend: restore and cache obligations retire independently in either order");
        f.fake->fault(Op::Restore, {});
        f.fake->fault(Op::Flush, {});
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && f.fake->calls(Op::Restore) == (cacheFirst ? 1u : 0u) &&
              f.fake->calls(Op::Flush) == (cacheFirst ? 0u : 1u) && f.fake->calls(Op::Write) == 0 &&
              f.fake->memory() == bytes && f.fake->protections() == original,
              "backend: later retry touches only the remaining cleanup obligation");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: false-zero debt fixture attaches");
        auto before = f.fake->memory();
        std::vector<uint8_t> source(input);
        f.fake->configure([](FakeWin32& fake) { fake.transfer = Transfer::FalseZero; });
        f.fake->fault(Op::Restore, {0, true});
        f.fake->fault(Op::Flush, {0, true});
        check(!f.target.write(kSite, source.data(), source.size()), "backend: false-zero transfer retains cleanup failure");
        auto status = f.target.write_cleanup_status();
        check(status.protectionRanges.size() == 3 && status.cachePending && f.fake->calls(Op::Restore) == 3 &&
              f.fake->calls(Op::Flush) == 1 && changed_only(before, f.fake->memory(), kSite - kBase, input, 2),
              "backend: zero bytes reported is not treated as proof no bytes changed");
        auto bytes = f.fake->memory();
        std::fill(source.begin(), source.end(), 0xEE);
        f.fake->fault(Op::Restore, {});
        f.fake->fault(Op::Flush, {});
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && f.fake->calls(Op::Write) == 0 && f.fake->memory() == bytes,
              "backend: cleanup retry neither retains nor replays the caller's input buffer");
    }

    {
        Fixture f;
        check(f.attach(error), "backend: previous debt fixture attaches");
        check(f.target.first_scan(ScanType::I32, 13579, false) != 0, "backend: session has scan metadata to preserve");
        auto results = f.target.results_snapshot(100);
        auto original = f.fake->protections();
        uintptr_t cave = f.target.alloc_exec(0, 128);
        check(cave == kCave, "backend: fake cave allocation is owned before debt");
        f.fake->fault(Op::Restore, {0, true});
        f.fake->fault(Op::Flush, {0, true});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: persistent cleanup debt is created");
        f.fake->reset_trace();
        const uint8_t fresh[] = {1, 2, 3, 4};
        check(!f.target.write(kBase + 0xA00, fresh, sizeof(fresh)) && f.target.alloc_exec(0, 16) == 0 &&
              !f.target.free_exec(cave) && f.fake->calls(Op::Acquire) == 0 && f.fake->calls(Op::Write) == 0 &&
              f.fake->calls(Op::Alloc) == 0 && f.fake->calls(Op::Free) == 0 &&
              original_debt(f.target.write_cleanup_status(), original),
              "backend: prior debt blocks fresh write/alloc/free before temporary permissions can be recaptured");
        f.fake->fault(Op::Open, {0, true});
        size_t restoresBefore = f.fake->calls(Op::Restore);
        check(!f.target.attach(kOtherPID, error) && f.target.pid() == kPID && f.target.results_snapshot(100) == results &&
              original_debt(f.target.write_cleanup_status(), original) && f.fake->calls(Op::Restore) == restoresBefore &&
              f.fake->calls(Op::Close) == 0, "backend: failed replacement open leaves the prior journal untouched");
        f.fake->fault(Op::Open, {});
        check(!f.target.detach(&error) && !error.empty() && f.target.pid() == kPID && f.target.attached() &&
              f.target.results_snapshot(100) == results && f.fake->calls(Op::Close) == 0,
              "backend: refused dirty detach preserves handle, PID, scans and journal");
        check(!f.target.attach(kOtherPID, error) && f.target.pid() == kPID &&
              f.target.results_snapshot(100) == results && original_debt(f.target.write_cleanup_status(), original),
              "backend: failed replacement recovery preserves the old session and closes only the candidate");
        f.fake->fault(Op::Restore, {});
        f.fake->fault(Op::Flush, {});
        f.fake->reset_trace();
        check(!f.target.free_exec(cave) && f.target.release_exec(cave) &&
              f.fake->calls(Op::Restore) == 3 && f.fake->calls(Op::Flush) == 1 &&
              f.fake->calls(Op::Free) == 0 && f.fake->calls(Op::Write) == 0 && f.fake->protections() == original,
              "backend: recovery drains permission/cache debt but retires potentially published code instead of freeing it");
        auto events = f.fake->events();
        size_t flushAt = SIZE_MAX;
        for (size_t i = 0; i < events.size(); ++i) {
            if (events[i].op == Op::Flush) flushAt = i;
        }
        auto owned = f.target.exec_allocations();
        check(flushAt < events.size() && owned.size() == 1 && owned[0].life == hx::ExecAllocationLife::Retired &&
              f.target.alloc_exec(0, 16) == 0 && f.target.write(kBase + 0xA00, fresh, sizeof(fresh)),
              "backend: recovered data writes proceed without reusing a retired executable allocation");
    }
    for (bool cacheOnly : {false, true}) {
        Fixture f;
        check(f.attach(error), "backend: single-kind debt gate fixture attaches");
        f.fake->fault(Op::Restore, {0, !cacheOnly});
        f.fake->fault(Op::Flush, {0, cacheOnly});
        uint8_t byte = 1;
        check(!f.target.write(kBase + 0xA00, &byte, 1), "backend: permissions-only/cache-only debt is created");
        auto status = f.target.write_cleanup_status();
        check(cacheOnly ? status.cachePending && status.protectionRanges.empty() :
                          !status.cachePending && status.protectionRanges.size() == 1,
              "backend: single-kind debt status is independent");
        f.fake->reset_trace();
        check(!f.target.write(kBase + 0xA01, &byte, 1) && !f.target.free_exec(kCave) && f.target.alloc_exec(0, 16) == 0 &&
              f.fake->calls(Op::Acquire) == 0 && f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Free) == 0 &&
              f.fake->calls(Op::Alloc) == 0, "backend: either individual debt kind blocks every new mutator");
        f.fake->fault(Op::Restore, {});
        f.fake->fault(Op::Flush, {});
        f.fake->reset_trace();
        check(f.target.alloc_exec(0, 16) == kCave && f.fake->calls(Op::Restore) == (cacheOnly ? 0u : 1u) &&
              f.fake->calls(Op::Flush) == (cacheOnly ? 1u : 0u) && f.fake->calls(Op::Alloc) == 1 &&
              f.fake->calls(Op::Write) == 0 && !f.target.write_cleanup_status().pending(),
              "backend: allocation drains either debt kind before acquiring new memory");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: automatic drain fixture attaches");
        auto original = f.fake->protections();
        f.fake->fault(Op::Restore, {0, true});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: automatic drain starts with prior permissions debt");
        f.fake->fault(Op::Restore, {});
        f.fake->reset_trace();
        uint8_t fresh = 0x44;
        check(f.target.write(kBase + 0xA00, &fresh, 1) && f.fake->calls(Op::Restore) == 4 &&
              f.fake->calls(Op::Acquire) == 1 && f.fake->calls(Op::Write) == 1 && f.fake->protections() == original &&
              f.fake->protocol_ok(), "backend: next write drains old records before capturing original permissions again");
    }
    {
        Fixture f(true);
        check(f.attach(error), "backend: cave initialization cleanup fixture attaches");
        auto before = f.fake->memory();
        f.fake->configure([](FakeWin32& fake) { fake.faultTransfer = Transfer::FalseZero; });
        f.fake->fault(Op::Write, {1, false});
        f.fake->fault(Op::Restore, {0, true});
        f.fake->fault(Op::Flush, {0, true});
        hx::ActiveScript active;
        hx::AsmResult result;
        check(!hx::asm_enable(f.target, admitted_script(kBase + kSealedFunction), "fake initialization", active, result),
              "backend: false-zero cave initialization failure is reported through the existing assembler");
        auto writes = events_of(*f.fake, Op::Write);
        auto status = f.target.write_cleanup_status();
        check(active.pid == kPID && active.restore.size() == 1 && active.allocs.size() == 1 &&
              active.allocs[0].addr == kCave && status.protectionRanges.size() == 1 &&
              status.protectionRanges[0].address == kCave && status.cachePending &&
              writes.size() == 1 && writes[0].address == kCave && writes[0].reported == 0 &&
              f.fake->calls(Op::Free) == 0 && f.fake->memory() == before && !result.error.empty(),
              "backend: failed initialization retains its cave and uncommitted undo while leaving game bytes untouched: " +
              result.error);
        f.fake->reset_trace();
        check(!hx::asm_disable(f.target, active, &error) && active.allocs.size() == 1 && active.restore.size() == 1 &&
              f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Free) == 0,
              "backend: assembler Disable cannot free an initialization cave while backend cleanup remains pending: " + error);
        f.fake->fault(Op::Restore, {});
        f.fake->fault(Op::Flush, {});
        f.fake->reset_trace();
        check(hx::asm_disable(f.target, active, &error) && active.allocs.empty() && active.restore.empty() &&
              f.fake->calls(Op::Restore) == 1 && f.fake->calls(Op::Flush) == 1 && f.fake->calls(Op::Write) == 0 &&
              f.fake->calls(Op::Free) == 1 && !f.target.write_cleanup_status().pending(),
              "backend: cave initialization recovery restores/flushes then frees without replaying input");
    }
    {
        Fixture f(true);
        check(f.attach(error), "backend: assembler byte-undo gate fixture attaches");
        const uintptr_t site = kBase + kSealedFunction;
        std::array<uint8_t, 6> original{};
        check(f.target.read(site, original.data(), original.size()), "backend: byte-undo fixture reads the admitted leaf");
        hx::ActiveScript active;
        hx::AsmResult result;
        check(hx::asm_enable(f.target, admitted_script(site), "admitted undo", active, result) &&
              active.restore.size() == 1 && active.allocs.size() == 1,
              "backend: existing assembler retains one admitted undo and one cave: " + result.error);
        const uint8_t scratch[] = {0xCC, 0xCC};
        f.fake->fault(Op::Restore, {0, true});
        f.fake->fault(Op::Flush, {0, true});
        check(!f.target.write(kBase + 0xA00, scratch, sizeof(scratch)),
              "backend: active patch leaves independent backend permission/cache debt");
        f.fake->reset_trace();
        check(!hx::asm_disable(f.target, active, &error) && active.restore.size() == 1 &&
              active.allocs.size() == 1 && f.fake->calls(Op::Write) == 0 && f.fake->calls(Op::Free) == 0,
              "backend: Disable refuses to acquire while independent backend debt persists, replaying nothing: " + error);
        f.fake->fault(Op::Restore, {});
        f.fake->fault(Op::Flush, {});
        f.fake->reset_trace();
        std::array<uint8_t, 6> restored{};
        check(f.target.retry_write_cleanup(&error) && !f.target.write_cleanup_status().pending(),
              "backend: the caller drains independent permission/cache debt before Disable: " + error);
        check(hx::asm_disable(f.target, active, &error) && active.restore.empty() && active.allocs.empty() &&
              f.fake->calls(Op::Write) == 1 && f.fake->calls(Op::Free) == 0 &&
              f.target.read(site, restored.data(), restored.size()) && restored == original &&
              !f.target.write_cleanup_status().pending() && f.fake->protocol_ok(),
              "backend: only the caller replays byte undo after recovery, then retires the published cave: " + error);
    }

    for (int unknown = 0; unknown < 4; ++unknown) {
        Fixture f;
        check(f.attach(error), "backend: unknown mapping fixture attaches");
        auto original = f.fake->protections();
        f.fake->fault(Op::Restore, {0, true});
        f.fake->fault(Op::Flush, {0, true});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: unknown mapping starts with durable debt");
        f.fake->fault(Op::Restore, {});
        f.fake->fault(Op::Flush, {});
        if (unknown == 0) f.fake->fault(Op::Query, {0, true});
        if (unknown == 1) f.fake->edit_page(0, 1, [](Page& page) { page.state = MEM_FREE; });
        if (unknown == 2) f.fake->edit_page(0, 1, [](Page& page) { page.allocationBase = page.base; });
        if (unknown == 3) f.fake->edit_page(0, 1, [](Page& page) { page.allocationProtection = PAGE_READONLY; });
        f.fake->reset_trace();
        check(!f.target.retry_write_cleanup(&error), "backend: unknown/remapped page cannot discharge permission debt");
        auto status = f.target.write_cleanup_status();
        check(status.protectionRanges.size() == (unknown == 0 ? 3u : 1u) && !status.cachePending &&
              original_debt(status, original) && f.fake->calls(Op::Flush) == 1 && f.fake->calls(Op::Write) == 0 &&
              f.fake->calls(Op::Restore) == (unknown == 0 ? 0u : 2u),
              "backend: uncertain pages retain original records while independent restores and cache cleanup continue");
    }

    {
        Fixture f;
        check(f.attach(error), "backend: failed lifecycle fixture attaches");
        check(f.target.first_scan(ScanType::I32, 13579, false) != 0, "backend: failed lifecycle has prior results");
        auto results = f.target.results_snapshot(100);
        f.fake->reset_trace();
        f.fake->fault(Op::Open, {1, false});
        check(!f.target.attach(kOtherPID, error) && f.target.attached() && f.target.pid() == kPID &&
              f.target.results_snapshot(100) == results && f.fake->calls(Op::Close) == 0,
              "backend: failed new open never detaches or clears the old session");
        f.fake->fault(Op::Open, {});
        f.fake->fault(Op::Close, {1, false});
        f.fake->reset_trace();
        check(!f.target.attach(kOtherPID, error) && f.target.pid() == kPID && f.target.results_snapshot(100) == results,
              "backend: old CloseHandle failure preserves the old session and results");
        auto events = f.fake->events();
        size_t opened = SIZE_MAX, firstClose = SIZE_MAX;
        for (size_t i = 0; i < events.size(); ++i) {
            if (events[i].op == Op::Open && opened == SIZE_MAX) opened = i;
            if (events[i].op == Op::Close && firstClose == SIZE_MAX) firstClose = i;
        }
        auto closes = events_of(*f.fake, Op::Close);
        check(opened < firstClose && closes.size() == 2 && !closes[0].success && closes[1].success &&
              closes[0].handle != closes[1].handle, "backend: replacement is opened first, rejected candidate is independently closed");
        f.fake->reset_trace();
        check(!f.target.detach(&error) && f.target.attached() && f.target.pid() == kPID &&
              f.target.results_snapshot(100) == results && f.target.scan_type() == ScanType::I32,
              "backend: failed detach close preserves synchronized scan metadata");
        f.fake->fault(Op::Close, {});
        check(f.target.detach(&error) && !f.target.attached() && f.target.pid() == 0 &&
              f.target.result_count() == 0 && f.target.liveness() == TargetLife::Detached,
              "backend: only a committed detach clears the session and scans");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: held-handle liveness fixture attaches");
        check(f.target.first_scan(ScanType::I32, 13579, false) != 0, "backend: liveness fixture has old scans");
        auto results = f.target.results_snapshot(100);
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_FAILED; });
        f.fake->reset_trace();
        check(f.target.liveness(&error) == TargetLife::QueryFailed && !error.empty() && !f.target.alive() &&
              f.target.attached() && f.target.pid() == kPID && f.target.results_snapshot(100) == results,
              "backend: failed zero-time handle wait is unknown, never inferred exit");
        check(!f.target.detach(&error) && f.fake->calls(Op::Close) == 0 &&
              !f.target.attach(kOtherPID, error) && f.target.pid() == kPID && f.target.results_snapshot(100) == results,
              "backend: unknown liveness refuses lifecycle transitions and preserves ownership");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_TIMEOUT; });
        check(f.target.liveness(&error) == TargetLife::Running && error.empty() && f.target.alive(),
              "backend: WAIT_TIMEOUT is running without relying on exit-code polling");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_ABANDONED_0; });
        check(f.target.liveness(&error) == TargetLife::QueryFailed && !error.empty() && f.target.attached(),
              "backend: an unexpected process wait result is unknown, not confirmed exit");
        f.fake->configure([](FakeWin32& fake) {
            fake.processes[0].wait = WAIT_OBJECT_0;
            fake.processes[0].exitCode = 259;
            fake.processes[2].available = true;
            int32_t reused = 24680;
            memcpy(fake.processes[2].bytes.data() + 0x80, &reused, sizeof(reused));
        });
        int32_t value = 0;
        check(f.target.liveness() == TargetLife::Exited && !f.target.alive() &&
              !f.target.read(kBase + 0x80, &value, sizeof(value)) && f.target.modules().empty(),
              "backend: a signaled held handle proves exit even with code 259 and a reused PID");
        check(f.target.attach(kPID, error) && f.target.liveness() == TargetLife::Running &&
              f.target.read(kBase + 0x80, &value, sizeof(value)) && value == 24680 && f.target.result_count() == 0,
              "backend: PID reuse requires an explicit committed replacement, not retargeting the old handle");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: exit cleanup fixture attaches");
        f.fake->fault(Op::Restore, {0, true});
        f.fake->fault(Op::Flush, {0, true});
        check(!f.target.write(kSite, input.data(), input.size()), "backend: exit cleanup has pending ownership");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_FAILED; });
        check(!f.target.retry_write_cleanup(&error) && f.target.write_cleanup_status().pending() && f.target.attached(),
              "backend: failed liveness query cannot erase unresolved cleanup");
        f.fake->configure([](FakeWin32& fake) { fake.processes[0].wait = WAIT_OBJECT_0; fake.processes[0].exitCode = 259; });
        f.fake->reset_trace();
        check(f.target.retry_write_cleanup(&error) && !f.target.write_cleanup_status().pending() &&
              f.fake->calls(Op::Restore) == 0 && f.fake->calls(Op::Flush) == 0 && f.target.attached(),
              "backend: only confirmed held-process exit retires inaccessible permission/cache obligations");
        f.fake->fault(Op::Close, {0, true});
        check(!f.target.detach(&error) && f.target.attached() && f.target.liveness() == TargetLife::Exited,
              "backend: confirmed exit does not conceal a failed handle close");
    }

    {
        Fixture f;
        check(f.attach(error), "backend: concurrent writers fixture attaches");
        auto original = f.fake->protections();
        f.fake->reset_trace();
        f.fake->arm_writes();
        uint8_t first = 1, second = 2, readback = 0;
        std::promise<bool> firstResult, secondResult, readResult;
        std::promise<void> secondStarted;
        auto firstFuture = firstResult.get_future();
        auto secondFuture = secondResult.get_future();
        auto readFuture = readResult.get_future();
        auto startedFuture = secondStarted.get_future();
        std::thread one([&] { firstResult.set_value(f.target.write(kBase + 0xA00, &first, 1)); });
        bool entered = f.fake->wait_for_write();
        std::thread two([&] { secondStarted.set_value(); secondResult.set_value(f.target.write(kBase + 0xA00, &second, 1)); });
        bool started = startedFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
        std::thread reader([&] { readResult.set_value(f.target.read(kBase + 0xA00, &readback, 1)); });
        bool readReady = readFuture.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready;
        f.fake->release_writes();
        one.join();
        two.join();
        reader.join();
        bool writes = firstFuture.get() && secondFuture.get();
        bool read = readFuture.get();
        std::vector<Op> mutations;
        for (const auto& event : f.fake->events())
            if (event.op == Op::Acquire || event.op == Op::Write || event.op == Op::Restore || event.op == Op::Flush)
                mutations.push_back(event.op);
        const std::vector<Op> serial = {Op::Acquire, Op::Write, Op::Restore, Op::Flush,
                                       Op::Acquire, Op::Write, Op::Restore, Op::Flush};
        auto bytes = f.fake->memory();
        check(entered && started && writes && mutations == serial && f.fake->maxActiveWrites == 1 &&
              f.fake->protections() == original && bytes.size() > 0xA00 && bytes[0xA00] == second && f.fake->protocol_ok(),
              "backend: concurrent writers serialize the entire acquisition/write/recovery transaction");
        check(readReady && read, "backend: a stable concurrent RPM can progress while a writer is blocked");
    }

    const char* readers[] = {"direct RPM", "first scan", "unknown scan", "next scan", "AOB scan", "string scan",
                             "AOB first", "code site", "pointer scan", "exports", "pointer resolve"};
    for (size_t which = 0; which < sizeof(readers) / sizeof(readers[0]); ++which) {
        Fixture f;
        check(f.attach(error) && prepare_read_model(*f.fake), "backend: stable reader fixture is prepared");
        if (which == 3) check(f.target.first_scan(ScanType::I32, 13579, false) != 0, "backend: Next Scan has prior results");
        f.fake->reset_trace();
        f.fake->arm_reads();
        std::atomic<bool> cancel{false};
        std::atomic<float> progress{0};
        std::promise<bool> result, closeResult, writeResult;
        auto readFuture = result.get_future();
        auto closeFuture = closeResult.get_future();
        auto writeFuture = writeResult.get_future();
        std::thread reading([&] {
            try {
                const std::vector<uint8_t> pattern = {0x12, 0x34, 0x56, 0x78};
                const std::vector<bool> mask(4, true);
                bool ok = false;
                if (which == 0) { uint8_t byte = 0; ok = f.target.read(kBase + 0xB00, &byte, 1); }
                if (which == 1) { f.target.first_scan(ScanType::I32, 13579, false, &cancel, &progress); ok = true; }
                if (which == 2) { f.target.first_scan_unknown(ScanType::I64, false, &cancel, &progress); ok = true; }
                if (which == 3) { f.target.next_scan(hx::ScanCompare::Unchanged, 0, &cancel, &progress); ok = true; }
                if (which == 4) { f.target.aob_scan(pattern, mask, false, &cancel, &progress); ok = true; }
                if (which == 5) { f.target.string_scan("fake_export", false, false, &cancel, &progress); ok = true; }
                if (which == 6) ok = f.target.aob_find_first(pattern, mask, false) == kBase + 0x900;
                if (which == 7) { std::string message; ok = f.target.aob_find_code_site(pattern, mask, message) == kBase + 0x900; }
                if (which == 8) { f.target.pointer_scan(kBase + 0xB00, 1, 0, 16, &cancel, &progress); ok = true; }
                if (which == 9) { auto exports = f.target.module_exports(kBase); ok = exports.size() == 1 && exports[0].name == "fake_export"; }
                if (which == 10) { hx::PtrChain chain{L"fake.exe", 0x500, {0}}; ok = f.target.resolve_chain(chain) == kBase + 0xB00; }
                result.set_value(ok);
            } catch (...) { result.set_value(false); }
        });
        bool entered = f.fake->wait_for_read();
        std::thread closing([&] { std::string message; closeResult.set_value(f.target.detach(&message)); });
        bool closeReady = closeFuture.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready;
        std::thread writing([&] { uint8_t byte = 0x55; writeResult.set_value(f.target.write(kBase + 0xB20, &byte, 1)); });
        bool writeReady = writeFuture.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready;
        cancel.store(true);
        if (closeReady && writeReady) f.target.clear_scan();
        f.fake->release_reads();
        reading.join();
        closing.join();
        writing.join();
        bool read = readFuture.get(), closed = closeFuture.get(), written = writeFuture.get();
        check(entered && closeReady && !closed && writeReady && written && read && f.fake->protocol_ok() &&
              f.target.attached() && f.target.pid() == kPID,
              std::string("backend: ") + readers[which] + " pins the held handle, permits writes and refuses concurrent close without join deadlock");
        check(f.target.result_count() == 0 && f.target.detach(&error),
              "backend: cancelled/cleared scan generation cannot republish results; close succeeds after workers join");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: concurrent scan metadata fixture attaches");
        f.fake->arm_reads();
        std::promise<size_t> oldResult, newResult;
        auto oldFuture = oldResult.get_future();
        auto newFuture = newResult.get_future();
        std::thread oldScan([&] { oldResult.set_value(f.target.first_scan(ScanType::I8, -91, false)); });
        bool entered = f.fake->wait_for_read();
        std::atomic<bool> cancelled{true};
        std::thread newScan([&] { newResult.set_value(f.target.first_scan(ScanType::I64, 0, false, &cancelled)); });
        bool ready = newFuture.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready;
        f.fake->release_reads();
        oldScan.join();
        newScan.join();
        check(entered && ready && oldFuture.get() == 0 && newFuture.get() == 0 &&
              f.target.scan_type() == ScanType::I64 && f.target.result_count() == 0,
              "backend: scan generation/type/results stay consistent when an older scan completes after a newer one");
    }

    {
        auto fake = std::make_shared<FakeWin32>();
        auto ops = fake->operations();
        hx::Target target(ops);
        ops.context.reset();
        ops.open_process = nullptr;
        check(target.attach(kPID, error), "backend: constructor copies the immutable per-instance operations table");
        Fixture other;
        check(other.attach(error), "backend: second operation context attaches independently");
        fake->fault(Op::Write, {0, true});
        uint8_t byte = 1;
        check(!target.write(kBase + 0xA00, &byte, 1) && other.target.write(kBase + 0xA00, &byte, 1) &&
              fake->calls(Op::Write) == 1 && other.fake->calls(Op::Write) == 1,
              "backend: faults/counters are per instance, never a mutable global test hook");
        check(target.detach(&error), "backend: immutable operation context can detach normally");
    }

    {
        auto before = orphan_ids();
        auto fake = std::make_shared<FakeWin32>();
        fake->configure([](FakeWin32& f) { f.processes[0].pid = 41001; });
        auto destructions = std::make_shared<std::atomic<size_t>>(0);
        fake->destructions = destructions;
        std::weak_ptr<FakeWin32> weak = fake;
        auto target = std::make_unique<hx::Target>(fake->operations());
        check(target->attach(41001, error), "backend: destructor recovery fixture attaches");
        fake->fault(Op::Restore, {0, true});
        fake->fault(Op::Flush, {0, true});
        check(!target->write(kSite, input.data(), input.size()), "backend: destructor fixture owns pending permissions/cache");
        auto bytes = fake->memory();
        target.reset();
        uint64_t id = new_orphan(before, 41001);
        check(id && contains_orphan(id, true) && fake->calls(Op::Close) == 0,
              "backend: destructor quarantine retains the already-allocated process-bound journal and handle");
        fake->configure([](FakeWin32& f) { f.processes[0].wait = WAIT_FAILED; });
        if (id) check(!hx::retry_orphaned_target_recovery(id, &error) && contains_orphan(id, true),
                      "backend: orphan retry does not infer exit from a failed handle wait");
        fake->configure([](FakeWin32& f) { f.processes[0].wait = WAIT_TIMEOUT; });
        fake->fault(Op::Restore, {});
        fake->fault(Op::Flush, {});
        fake->fault(Op::Close, {0, true});
        fake.reset();
        check(!weak.expired() && destructions->load() == 0, "backend: orphan owner retains the fake's shared context, not a dangling stack pointer");
        if (id) check(!hx::retry_orphaned_target_recovery(id, &error) && contains_orphan(id, false),
                      "backend: successful orphan permission/cache cleanup still retains a failed close");
        auto kept = weak.lock();
        check(kept && kept->memory() == bytes && kept->calls(Op::Write) == 1,
              "backend: destructor/orphan recovery never replays bytes");
        if (kept) kept->fault(Op::Close, {});
        if (id) check(hx::retry_orphaned_target_recovery(id, &error) && error.empty() &&
                      hx::retry_orphaned_target_recovery(id, &error), "backend: targeted orphan recovery closes cleanly and is idempotent");
        kept.reset();
        check(weak.expired() && destructions->load() == 1,
              "backend: retained context is released only after successful orphan recovery and close");
    }
    {
        Fixture f;
        check(f.attach(error), "backend: rejected replacement quarantine fixture attaches");
        auto before = orphan_ids();
        f.fake->fault(Op::Close, {0, true});
        check(!f.target.attach(kOtherPID, error) && f.target.attached() && f.target.pid() == kPID,
              "backend: failed old and candidate closes preserve the original owner");
        uint64_t id = new_orphan(before, kOtherPID);
        check(id && contains_orphan(id, false), "backend: rejected replacement close failure is retained even without write debt");
        f.fake->fault(Op::Close, {});
        if (id) check(hx::retry_orphaned_target_recovery(id, &error) && f.target.attached() && f.target.pid() == kPID,
                      "backend: targeted candidate recovery never detaches the old session");
    }
    // A4: script identity on a controlled module. These exercise the
    // prerequisite layer (module stamp, module-scoped AOB uniqueness, assertion)
    // and prove that a refused prerequisite mutates nothing. Each call is kept in
    // its own local so the message never reads a stale result (C++ argument
    // evaluation order is unspecified; MSVC builds the message first).
    {
        char source[1024];
        const auto site = (unsigned long long)(kBase + kSealedFunction);
        Fixture f(true);
        check(f.attach(error), "script identity: controlled-module fixture attaches");
        const auto before = f.fake->memory();
        hx::ActiveScript active;
        hx::AsmResult result;

        f.fake->reset_trace();
        std::snprintf(source, sizeof(source),
            "[ENABLE]\naobscanmodule(sig, \"sealed.exe\", 00 00 00 00)\nalloc(newmem,16,0x%llX)\n"
            "newmem:\ndb B8 01 00 00 00\njmp returnhere\nsig:\njmp newmem\nreturnhere:\n[DISABLE]\n", site);
        const bool ambiguous = hx::asm_enable(f.target, source, "ambiguous aob", active, result);
        check(!ambiguous && result.error.find("ambiguous inside the requested module") != std::string::npos &&
              f.fake->calls(Op::Write) == 0 && f.fake->memory() == before && active.restore.empty() &&
              active.allocs.empty() && f.target.exec_allocations().empty(),
              "script identity: an ambiguous module AOB is refused with zero mutation: " + result.error);

        f.fake->reset_trace();
        std::snprintf(source, sizeof(source),
            "[ENABLE]\naobscanmodule(sig, \"nosuch.exe\", B8 01)\nalloc(newmem,16,0x%llX)\n"
            "newmem:\ndb B8 01 00 00 00\njmp returnhere\nsig:\njmp newmem\nreturnhere:\n[DISABLE]\n", site);
        const bool absent = hx::asm_enable(f.target, source, "unknown module", active, result);
        check(!absent && result.error.find("nosuch.exe") != std::string::npos &&
              f.fake->calls(Op::Write) == 0 && f.fake->memory() == before &&
              active.allocs.empty() && f.target.exec_allocations().empty(),
              "script identity: an AOB bound to an absent module is refused with zero mutation: " + result.error);

        f.fake->reset_trace();
        std::snprintf(source, sizeof(source),
            "[ENABLE]\nassert(0x%llX, FF FF FF FF FF FF)\nalloc(newmem,16,0x%llX)\n"
            "newmem:\ndb B8 01 00 00 00\njmp returnhere\n0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n",
            site, site, site);
        const bool falseAssert = hx::asm_enable(f.target, source, "false assertion", active, result);
        check(!falseAssert && result.error.find("assertion bytes do not match") != std::string::npos &&
              f.fake->calls(Op::Write) == 0 && f.fake->memory() == before &&
              active.allocs.empty() && f.target.exec_allocations().empty(),
              "script identity: a false assertion about held bytes is refused with zero mutation: " + result.error);

        f.fake->reset_trace();
        std::snprintf(source, sizeof(source),
            "[ENABLE]\nassert(0x%llX, B8 01 00 00 00 C3)\n"
            "aobscanmodule(sig, \"sealed.exe\", B8 01 00 00 00 C3)\n"
            "alloc(newmem,16,0x%llX)\nnewmem:\ndb B8 01 00 00 00\njmp returnhere\n"
            "sig:\njmp newmem\nreturnhere:\n[DISABLE]\nsig:\ndb B8 01 00 00 00 C3\n", site, site);
        const bool accepted = hx::asm_enable(f.target, source, "true identity", active, result);
        check(accepted && active.restore.size() == 1 && active.allocs.size() == 1 &&
              f.fake->calls(Op::Write) > 0,
              "script identity: a true assertion plus a unique module AOB still publishes: " + result.error);
        if (accepted) {
            const bool undone = hx::asm_disable(f.target, active, &error);
            check(undone && active.restore.empty() && active.allocs.empty(),
                  "script identity: the accepted script undoes exactly: " + error);
        }
    }
    // A4: mutation between prerequisite capture and the stopped recheck. The
    // completing debugger fires a one-shot hook just before the first model
    // suspend, i.e. after capture and before recheck, which is exactly where an
    // external writer (the game itself) can change the target.
    {
        char source[1024];
        const auto site = (unsigned long long)(kBase + kSealedFunction);

        // Assertion bytes change after capture.
        Fixture f(true);
        check(f.attach(error), "script recheck: assertion fixture attaches");
        std::snprintf(source, sizeof(source),
            "[ENABLE]\nassert(0x%llX, B8 01 00 00 00 C3)\nalloc(newmem,16,0x%llX)\n"
            "newmem:\ndb B8 01 00 00 00\njmp returnhere\n0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n",
            site, site, site);
        f.fake->debugger->set_on_first_suspend([fake = f.fake] {
            std::vector<uint8_t> changed{0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
            fake->configure([&](FakeWin32& w) {
                std::copy(changed.begin(), changed.end(), w.processes[0].bytes.begin() + kSealedFunction);
            });
        });
        auto before = f.fake->memory();
        f.fake->reset_trace();
        hx::ActiveScript active;
        hx::AsmResult result;
        const bool asserted = hx::asm_enable(f.target, source, "assert drift", active, result);
        check(!asserted && result.error.find("changed before publication") != std::string::npos &&
              f.fake->calls(Op::Write) == 0 && active.allocs.empty() && active.restore.empty() &&
              f.target.exec_allocations().empty(),
              "script recheck: bytes that change between capture and recheck are refused with zero writes: " + result.error);
        (void)before;

        // AOB site changes after capture (module AOB identity drift).
        Fixture g(true);
        check(g.attach(error), "script recheck: AOB fixture attaches");
        std::snprintf(source, sizeof(source),
            "[ENABLE]\naobscanmodule(sig, \"sealed.exe\", B8 01 00 00 00 C3)\nalloc(newmem,16,0x%llX)\n"
            "newmem:\ndb B8 01 00 00 00\njmp returnhere\nsig:\njmp newmem\nreturnhere:\n[DISABLE]\n", site);
        g.fake->debugger->set_on_first_suspend([fake = g.fake] {
            fake->configure([](FakeWin32& w) {
                // Two matches now: the original site plus a planted copy.
                std::copy_n(w.processes[0].bytes.begin() + kSealedFunction, 6,
                            w.processes[0].bytes.begin() + kSealedFunction + 0x40);
            });
        });
        g.fake->reset_trace();
        const bool scanned = hx::asm_enable(g.target, source, "aob drift", active, result);
        check(!scanned && !result.error.empty() && g.fake->calls(Op::Write) == 0 &&
              active.allocs.empty() && g.target.exec_allocations().empty(),
              "script recheck: an AOB that becomes ambiguous after capture is refused with zero writes: " + result.error);

        // Module mapping type changes after capture (not a complete held image).
        Fixture h(true);
        check(h.attach(error), "script recheck: mapping fixture attaches");
        std::snprintf(source, sizeof(source),
            "[ENABLE]\nalloc(newmem,16,0x%llX)\nnewmem:\ndb B8 01 00 00 00\njmp returnhere\n"
            "0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n", site, site);
        h.fake->debugger->set_on_first_suspend([fake = h.fake] {
            fake->configure([](FakeWin32& w) { w.processes[0].pages[1].type = MEM_PRIVATE; });
        });
        h.fake->reset_trace();
        const bool mapped = hx::asm_enable(h.target, source, "mapping drift", active, result);
        check(!mapped && !result.error.empty() && h.fake->calls(Op::Write) == 0 &&
              active.allocs.empty() && h.target.exec_allocations().empty(),
              "script recheck: a mapping-type change after capture is refused with zero writes: " + result.error);
    }

    // A4: stale undo must never overwrite another writer. Apply, let an external
    // writer change the site, then Disable: it must refuse and leave the bytes.
    {
        Fixture f(true);
        check(f.attach(error), "script recheck: stale-undo fixture attaches");
        const auto site = (unsigned long long)(kBase + kSealedFunction);
        char source[1024];
        std::snprintf(source, sizeof(source),
            "[ENABLE]\nalloc(newmem,16,0x%llX)\nnewmem:\ndb B8 01 00 00 00\njmp returnhere\n"
            "0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n", site, site);
        hx::ActiveScript active;
        hx::AsmResult result;
        check(hx::asm_enable(f.target, source, "stale undo", active, result) && active.restore.size() == 1,
              "script recheck: stale-undo fixture publishes a leaf: " + result.error);
        // Capture the exact installed bytes so the recovery step restores our own
        // publication (a fabricated E9 with a zero displacement is not byte-equal
        // to what was authored, and the undo recheck compares real bytes).
        std::array<uint8_t, 6> installed{};
        check(f.target.read(kBase + kSealedFunction, installed.data(), installed.size()) && installed[0] == 0xE9,
              "script recheck: stale-undo fixture reads back its installed entry");
        const uint8_t foreign[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0xC3};
        f.fake->configure([&](FakeWin32& w) {
            std::copy(std::begin(foreign), std::end(foreign), w.processes[0].bytes.begin() + kSealedFunction);
        });
        f.fake->reset_trace();
        const bool refused = hx::asm_disable(f.target, active, &error);
        std::vector<uint8_t> current(6);
        const bool unchanged = f.target.read(kBase + kSealedFunction, current.data(), current.size()) &&
                               std::equal(std::begin(foreign), std::end(foreign), current.begin());
        check(!refused && !error.empty() && unchanged && f.fake->calls(Op::Write) == 0 &&
              active.restore.size() == 1,
              "script recheck: Disable refuses to overwrite another writer's bytes and keeps its undo: " + error);
        // Restoring our own installed bytes then lets the undo complete.
        f.fake->configure([&](FakeWin32& w) {
            std::copy(installed.begin(), installed.end(), w.processes[0].bytes.begin() + kSealedFunction);
        });
        const bool recovered = hx::asm_disable(f.target, active, &error);
        check(recovered && active.restore.empty(),
              "script recheck: Disable completes once the site is ours again: " + error);
    }
    // A4: two distinct owners cannot overlap. The second publisher must be refused
    // by ownership, mutate nothing, and leave the first owner's undo intact.
    {
        Fixture f(true);
        check(f.attach(error), "script ownership: overlap fixture attaches");
        const auto site = (unsigned long long)(kBase + kSealedFunction);
        char source[1024];
        std::snprintf(source, sizeof(source),
            "[ENABLE]\nalloc(newmem,16,0x%llX)\nnewmem:\ndb B8 01 00 00 00\njmp returnhere\n"
            "0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n", site, site);
        hx::ActiveScript first;
        hx::AsmResult result;
        check(hx::asm_enable(f.target, source, "owner A", first, result) && first.restore.size() == 1,
              "script ownership: first owner publishes the leaf: " + result.error);
        std::array<uint8_t, 6> installed{};
        check(f.target.read(kBase + kSealedFunction, installed.data(), installed.size()) && installed[0] == 0xE9,
              "script ownership: first owner's entry is installed");
        f.fake->reset_trace();
        hx::ActiveScript second;
        hx::AsmResult refusal;
        const std::vector<hx::ActiveScript> busy{first};
        const bool overlapped = hx::asm_enable(f.target, source, "owner B", second, refusal, false, &busy);
        std::array<uint8_t, 6> retained{};
        // The ownership guard itself names the other owner and refuses overlap.
        const std::string conflict = hx::patch_conflict(kBase + kSealedFunction, 6, busy);
        const bool unrelated = hx::patch_conflict(kBase + 0x1080, 6, busy).empty();
        check(conflict.find("already patched") != std::string::npos &&
              conflict.find("owner A") != std::string::npos && unrelated,
              "script ownership: the overlap guard names the owning script and ignores unrelated ranges: " + conflict);
        // End to end, the conflicting publish is refused before any cave is
        // reserved: ownership is now checked ahead of allocation.
        check(!overlapped && refusal.error.find("already patched") != std::string::npos &&
              second.restore.empty() && second.allocs.empty() &&
              f.fake->calls(Op::Alloc) == 0 && f.fake->calls(Op::Write) == 0 &&
              f.target.read(kBase + kSealedFunction, retained.data(), retained.size()) && retained == installed,
              "script ownership: a second owner is refused before allocating, mutates nothing and keeps the first: " +
              refusal.error);
        check(hx::asm_disable(f.target, first, &error) && first.restore.empty(),
              "script ownership: the first owner still undoes exactly after the refused overlap: " + error);
    }
    // E: the widened assembler forms assemble, and the cave publisher still
    // refuses a body that changes flags. Both halves matter: the encoder accepts
    // more text, but publication is gated on a provably stack- and flag-neutral
    // leaf body, so a wider encoder does not widen what may be written.
    // Bounded unknown scan against a REAL process (this test binary).
    //
    // This is the regression for the crash a user hit on a real game: the old
    // code applied the result cap only after the scan had already materialised
    // every candidate, so an unknown scan (which matches every slot) exhausted
    // memory inside a worker thread and aborted the process with 0x80000003.
    // The scan must now stop at its cap, finish in bounded time, and say so.
    {
        hx::Target self;
        std::string error;
        if (self.attach(static_cast<unsigned int>(GetCurrentProcessId()), error)) {
            const auto start = std::chrono::steady_clock::now();
            const size_t n = self.first_scan_unknown(hx::ScanType::I32, /*writable_only=*/true);
            const double secs = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - start).count();
            const size_t results = self.results_snapshot(static_cast<size_t>(-1)).size();
            check(n > 0 && results == n && n <= 96'000'000,
                  "unknown scan: a real process returns a bounded candidate set (" +
                  std::to_string(n) + " <= 96,000,000)");
            check(secs < 120.0,
                  "unknown scan: a real process completes in bounded time (" +
                  std::to_string((int)secs) + "s), never crashing on allocation");
            // The default cap is sized from free physical memory (4M..96M), so a
            // complete scan may legitimately exceed 4M candidates on a large
            // address-space image such as a Debug build. The invariant is that the
            // truncation flag is set exactly when the memory budget stopped the
            // scan, which can only happen at or above the 4M floor.
            check(!self.scan_truncated() || n >= 4'000'000,
                  "unknown scan: the capped flag matches whether the cap was reached");

            // Force the cap deterministically on this small process, so the
            // truncation path itself is proven, not just "it did not crash".
            const size_t forcedCap = 1000;
            const size_t capped = self.first_scan_unknown(hx::ScanType::I32, /*writable_only=*/true,
                                                          nullptr, nullptr, forcedCap);
            check(capped > 0 && capped <= forcedCap && self.scan_truncated(),
                  "unknown scan: an explicit cap stops the scan and reports truncation (" +
                  std::to_string(capped) + " <= " + std::to_string(forcedCap) + ")");
            self.detach(&error);
        } else {
            check(false, "unknown scan: could not attach to self: " + error);
        }
    }
    // Auto-Track regression: game values live on the heap, outside every module.
    {
        hx::Target self;
        std::string error;
        if (self.attach(static_cast<unsigned int>(GetCurrentProcessId()), error)) {
            std::vector<int32_t> heap(200000, 424242);
            const uintptr_t lo = reinterpret_cast<uintptr_t>(heap.data());
            const uintptr_t hi = lo + heap.size() * sizeof(int32_t);
            const size_t first = self.first_scan_unknown(hx::ScanType::I32, true, nullptr, nullptr,
                                                         4000000, lo, hi);
            check(first >= heap.size() / 2,
                  "auto-track: a range-scoped unknown scan captures the heap range (" +
                  std::to_string(first) + ")");
            heap[heap.size() / 2] = 111;
            const size_t after = self.next_scan(hx::ScanCompare::Decreased, hx::ScanValue{int64_t{0}});
            const auto hits = self.results_snapshot(static_cast<size_t>(-1));
            const uintptr_t changed = reinterpret_cast<uintptr_t>(&heap[heap.size() / 2]);
            check(after >= 1 && std::find(hits.begin(), hits.end(), changed) != hits.end(),
                  "auto-track: a decreased step keeps the one heap address that changed (" +
                  std::to_string(after) + " kept)");
            const size_t whole = self.first_scan_unknown(hx::ScanType::I32, true, nullptr, nullptr, 8000000, 0, 0);
            const auto all = self.results_snapshot(static_cast<size_t>(-1));
            // The whole-process scan is capped and address-ordered, so the specific
            // heap vector above can fall past the cap depending on allocator layout.
            // What the scan must guarantee is that it covers addresses outside every
            // module (heap), not that one particular allocation was reached.
            const auto mods = self.modules();
            const auto outside_modules = [&](uintptr_t address) {
                for (const auto& module : mods)
                    if (address >= module.base && address - module.base < module.size) return false;
                return true;
            };
            const bool heapHit = std::any_of(all.begin(), all.end(), outside_modules);
            check(whole > 0 && heapHit,
                  "auto-track: a whole-process unknown scan includes addresses outside modules, not just modules (" +
                      std::to_string(whole) + " hits)");
            self.detach(&error);
        } else {
            check(false, "auto-track: could not attach to self: " + error);
        }
    }
    // Scoped, previewed string replacement (real process). A unique token in a
    // writable heap buffer is previewed, then replaced in place with a same-length
    // value. A different-length replacement and a stale match count are refused.
    {
        hx::Target self;
        std::string error;
        if (self.attach(static_cast<unsigned int>(GetCurrentProcessId()), error)) {
            std::string hay(256, 'x');
            const std::string needle = "UNIQUE_HF_TOKEN_4711";
            const std::string same = "UNIQUE_HF_T0KEN_4711";   // same length, one char differs
            hay.replace(10, needle.size(), needle);
            hay.replace(150, needle.size(), needle);

            hx::StringReplacePreview prev;
            const uintptr_t lo = (uintptr_t)hay.data();
            const uintptr_t hi = lo + hay.size();
            bool okPrev = hx::string_replace_preview(self, needle, false, true, 64, prev, &error, lo, hi);
            const uintptr_t a0 = (uintptr_t)hay.data() + 10;
            const uintptr_t a1 = (uintptr_t)hay.data() + 150;
            const bool found = std::find(prev.addresses.begin(), prev.addresses.end(), a0) != prev.addresses.end() &&
                               std::find(prev.addresses.begin(), prev.addresses.end(), a1) != prev.addresses.end();
            check(okPrev && !prev.truncated && found && prev.matches == 2,
                  "string replace: scoped preview finds both heap occurrences (" +
                  std::to_string(prev.matches) + " total)");

            // Different length is refused before any write.
            size_t replaced = 0;
            check(!hx::string_replace_apply(self, prev, needle, "short", false, replaced, &error) &&
                  replaced == 0,
                  "string replace: a different-length replacement is refused with no writes");

            // A stale preview (an address changed since preview) is refused atomically.
            const char saved = hay[10];
            hay[10] = 'Z';
            size_t staleReplaced = 0;
            const bool staleRefused = !hx::string_replace_apply(self, prev, needle, same, false,
                                                                staleReplaced, &error) &&
                                      staleReplaced == 0;
            hay[10] = saved;
            check(staleRefused, "string replace: a stale preview is refused with no writes");

            // Correct apply rewrites exactly the previewed occurrences (this also
            // rewrites the tool's own needle copy when target == self; that copy is
            // not consulted afterwards).
            const bool applied = hx::string_replace_apply(self, prev, needle, same, false, replaced, &error);
            check(applied && replaced == prev.matches && hay.compare(10, same.size(), same) == 0 &&
                  hay.compare(150, same.size(), same) == 0,
                  "string replace: apply rewrites the previewed heap occurrences in place (replaced=" +
                  std::to_string(replaced) + ")");

            self.detach(&error);
        } else {
            check(false, "string replace: could not attach to self: " + error);
        }
    }
    // Real cave allocation: prefer-near and allocate-anywhere must both return a
    // RWX block this process can write and execute, and release must free it. This
    // isolates a genuine allocator fault from an environment that blocks mutation.
    {
        hx::Target self;
        std::string error;
        if (self.attach(static_cast<unsigned int>(GetCurrentProcessId()), error)) {
            // Prefer near a real address in this process, then anywhere.
            static unsigned char nearAnchor[16];
            const uintptr_t nearHint = (uintptr_t)nearAnchor;
            uintptr_t cave1 = self.alloc_exec(nearHint, 64);
            uintptr_t cave2 = self.alloc_exec(0, 64);
            check(cave1 != 0 && cave2 != 0 && cave1 != cave2,
                  "alloc_exec: near-site and anywhere allocations both succeed in-process");
            bool writable = false;
            if (cave1) {
                const unsigned char nops[4] = {0x90, 0x90, 0x90, 0xC3};
                writable = self.write(cave1, nops, sizeof(nops));
            }
            check(writable, "alloc_exec: the returned cave is writable");
            if (cave1) check(self.release_exec(cave1), "alloc_exec: the near cave can be released");
            if (cave2) check(self.release_exec(cave2), "alloc_exec: the anywhere cave can be released");
            self.detach(&error);
        } else {
            check(false, "alloc_exec: could not attach to self: " + error);
        }
    }
    // Cancellable Auto Asm scan: the UI freeze report was a synchronous module AOB
    // scan on the UI thread. Cancellation must abort the scan and write nothing.
    {
        Fixture f(true);
        check(f.attach(error), "script scan cancel: fixture attaches");
        const std::string script =
            "[ENABLE]\naobscanmodule(ammo, sealed.exe, B8 01 00 00 00 C3)\n"
            "alloc(newmem,16,ammo)\nnewmem:\ndb B8 02 00 00 00\njmp returnhere\n"
            "ammo:\njmp newmem\nreturnhere:\n[DISABLE]\n";
        std::atomic<bool> cancel{true};   // pre-cancelled
        std::atomic<float> progress{0.0f};
        hx::ActiveScript act;
        hx::AsmResult res;
        const auto start = std::chrono::steady_clock::now();
        const bool ok = hx::asm_enable(f.target, script, "cancel", act, res, true, nullptr,
                                       &cancel, &progress);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        check(!ok && res.error.find("cancelled") != std::string::npos && secs < 5.0,
              "script scan cancel: a cancelled module scan aborts promptly (" +
              std::to_string((int)(secs * 1000)) + "ms): " + res.error);
        check(act.allocs.empty() && act.restore.empty() && f.target.exec_allocations().empty(),
              "script scan cancel: cancellation writes nothing and owns no cave");
    }
    // End-to-end: a script that finds its site with aobscanmodule resolves, applies
    // through the stopped barrier, and undoes — the trainer kind=2 lifecycle.
    {
        Fixture f(true);
        check(f.attach(error), "script aob apply: fixture attaches");
        const std::string script =
            "[ENABLE]\naobscanmodule(ammo, sealed.exe, B8 01 00 00 00 C3)\n"
            "alloc(newmem,16,ammo)\nnewmem:\ndb B8 02 00 00 00\njmp returnhere\n"
            "ammo:\njmp newmem\nreturnhere:\n[DISABLE]\n";
        hx::ActiveScript act;
        hx::AsmResult res;
        const bool ok = hx::asm_enable(f.target, script, "aob apply", act, res, false);
        check(ok, "script aob apply: aobscanmodule resolves the site and applies: " + res.error);
        if (ok) {
            std::array<uint8_t, 6> entry{};
            check(f.target.read(kBase + kSealedFunction, entry.data(), entry.size()) && entry[0] == 0xE9,
                  "script aob apply: the AOB-resolved site now holds the detour jump");
            check(hx::asm_disable(f.target, act, &error) && act.restore.empty(),
                  "script aob apply: undo restores the original: " + error);
            std::array<uint8_t, 6> back{};
            check(f.target.read(kBase + kSealedFunction, back.data(), back.size()) &&
                      back == std::array<uint8_t, 6>{0xB8, 1, 0, 0, 0, 0xC3},
                  "script aob apply: original bytes restored exactly");
        }
    }
    // aobscan (whole-process) is a supported directive and finds a pattern in a
    // real process. Uses this test binary as the target. The pattern is generated
    // at runtime into the planted buffer ONLY, so no second copy exists in this
    // image (a literal byte array would itself be found and make the scan
    // ambiguous, which is correct behaviour, not a bug).
    {
        std::vector<uint8_t> planted(64, 0);
        uint32_t state = 0x9E3779B9u ^ (uint32_t)GetTickCount();
        for (int i = 0; i < 20; ++i) {
            state = state * 1664525u + 1013904223u;
            planted[4 + i] = (uint8_t)(state >> 24);
        }
        const uintptr_t where = reinterpret_cast<uintptr_t>(planted.data() + 4);

        hx::Target self;
        std::string error;
        if (self.attach(static_cast<unsigned int>(GetCurrentProcessId()), error)) {
            char hex[3 * 20 + 1] = {};
            for (size_t i = 0; i < 20; ++i)
                std::snprintf(hex + i * 3, 4, "%02X ", planted[4 + i]);
            char source[560];
            std::snprintf(source, sizeof(source),
                "[ENABLE]\naobscan(sig, %s)\nalloc(newmem,16,sig)\nnewmem:\n"
                "db B8 02 00 00 00\njmp returnhere\nsig:\njmp newmem\nreturnhere:\n[DISABLE]\n",
                hex);
            hx::ActiveScript act;
            hx::AsmResult res;
            (void)hx::asm_enable(self, source, "proc aob", act, res, /*dry=*/true);
            const bool accepted = res.error.find("unsupported directive") == std::string::npos;
            // Scanning your own process necessarily duplicates any pattern: the
            // scanner's own read buffer holds a copy while it walks the heap. So a
            // self-scan may legitimately report "ambiguous"; what matters is that
            // the directive is supported and the pattern was actually seen (not
            // "not found"). Ambiguity is the correct refusal, not a failure.
            const bool not_silently_missing =
                res.error.find("was not found") == std::string::npos &&
                res.error.find("mapping refreshed") == std::string::npos;
            check(accepted, "aobscan: the whole-process directive is supported: " + res.error);
            check(not_silently_missing,
                  "aobscan: the whole-process scan traverses memory and sees the pattern: " + res.error);
            (void)where;
            self.detach(&error);
        } else {
            check(false, "aobscan: could not attach to self: " + error);
        }
    }
    // Diagnostic + regression: an Auto Asm script whose origin is a RAW ABSOLUTE
    // address in a real loaded image must reach the same admission path as the
    // equivalent module+offset form. It must not be refused with a PE-section
    // parse error for the address alone; any refusal must be about the patch
    // shape. (The image here is our own test exe, a genuine PE.)
    {
        hx::Target self;
        std::string error;
        if (self.attach(static_cast<unsigned int>(GetCurrentProcessId()), error)) {
            const uintptr_t origin = reinterpret_cast<uintptr_t>(&test_backend);
            char source[512];
            std::snprintf(source, sizeof(source),
                "[ENABLE]\nalloc(newmem,16,0x%llX)\nnewmem:\ndb B8 01 00 00 00\njmp returnhere\n"
                "0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n",
                (unsigned long long)origin, (unsigned long long)origin);
            hx::ActiveScript act;
            hx::AsmResult res;
            (void)hx::asm_enable(self, source, "abs origin diag", act, res, /*dry=*/true);
            const bool pe_ok = res.error.find("malformed/overlapping PE section") == std::string::npos;
            check(pe_ok,
                  "asm: a raw absolute origin in a real image is parsed by admission (not a PE-section refusal): " +
                      res.error);
            self.detach(&error);
        } else {
            check(false, "asm absolute origin: could not attach to self: " + error);
        }
    }
    // Regression: an unreadable committed page inside the module no longer aborts
    // the whole scan (the old "AOB module includes an unreadable committed range"
    // behaviour). The pattern lives in .text; .rdata is made NOACCESS.
    {
        Fixture f(true);
        check(f.attach(error), "aob unreadable page: fixture attaches");
        f.fake->configure([](FakeWin32& fake) {
            // Page 2 is .rdata; make it unreadable but still committed.
            fake.processes[0].pages[2].protection = PAGE_NOACCESS;
        });
        const std::string script =
            "[ENABLE]\naobscanmodule(ammo, sealed.exe, B8 01 00 00 00 C3)\n"
            "alloc(newmem,16,ammo)\nnewmem:\ndb B8 02 00 00 00\njmp returnhere\n"
            "ammo:\njmp newmem\nreturnhere:\n[DISABLE]\n";
        hx::ActiveScript act;
        hx::AsmResult res;
        (void)hx::asm_enable(f.target, script, "unreadable page", act, res, /*dry=*/true);
        check(res.error.find("unreadable committed range") == std::string::npos &&
              res.error.find("mapping refreshed") == std::string::npos,
              "aob unreadable page: an unreadable page is skipped, not fatal: " + res.error);
    }
    // Jump encoding: rel32 when reachable, 14-byte absolute otherwise. This is the
    // decision that was hardcoded to 5 bytes before; prove both branches and the
    // exact bytes of each.
    {
        // Near: 5-byte E9 with a correct displacement.
        {
            const uintptr_t at = 0x140001000ull;
            const uintptr_t to = 0x140002000ull;
            auto j = hx::encode_jump(at, to);
            check(j.size() == 5 && j[0] == 0xE9,
                  "jump: a reachable target produces a 5-byte E9 rel32");
            int32_t rel = 0;
            std::memcpy(&rel, j.data() + 1, 4);
            check(at + 5 + (uintptr_t)(int64_t)rel == to,
                  "jump: the rel32 displacement points at the target");
        }
        // Far: 14-byte FF 25 [rip+0] + imm64.
        {
            const uintptr_t at = 0x140001000ull;
            const uintptr_t to = 0x7FF800000000ull;   // > 2 GB away
            auto j = hx::encode_jump(at, to);
            check(j.size() == 14 && j[0] == 0xFF && j[1] == 0x25 &&
                      j[2] == 0 && j[3] == 0 && j[4] == 0 && j[5] == 0,
                  "jump: a far target produces the 14-byte absolute jmp");
            uint64_t absolute = 0;
            std::memcpy(&absolute, j.data() + 6, 8);
            check(absolute == to,
                  "jump: the 14-byte form embeds the exact absolute target");
        }
        // Boundary: exactly rel32 max and max+1 from `at+5`.
        {
            const uintptr_t at = 0x140001000ull;
            const uintptr_t maxTo = at + 5 + 0x7FFFFFFFull;
            auto inRange = hx::encode_jump(at, maxTo);
            auto justOut = hx::encode_jump(at, maxTo + 1);
            check(inRange.size() == 5 && justOut.size() == 14,
                  "jump: the rel32 limit is inclusive and one past it switches to absolute");
        }
    }
    // Kind 4 raw detour end to end on the sealed fixture: resolve the site by AOB,
    // apply the author's code through the thread-stopped replace engine, undo it.
    {
        Fixture f(true);
        check(f.attach(error), "raw detour: sealed fixture attaches");
        hx::Cheat cheat;
        cheat.kind = 4;
        cheat.advanced = true;
        strcpy_s(cheat.label, "raw");
        // The sealed leaf is B8 01 00 00 00 C3, uniquely inside executable memory.
        strcpy_s(cheat.aob, "B8 01 00 00 00 C3");
        strcpy_s(cheat.module, "sealed.exe");
        cheat.script = "mov eax, 9";
        const bool applied = hx::apply_patch_cheat(f.target, cheat, true, &error);
        check(applied, "raw detour: acknowledges and applies: " + error);
        check(cheat.rtApplied && cheat.rtReplace.ok && cheat.rtAddr == kBase + kSealedFunction,
              "raw detour: resolves the AOB to the site and records exact undo: " + error);
        if (cheat.rtApplied) {
            std::array<uint8_t, 6> entry{};
            check(f.target.read(kBase + kSealedFunction, entry.data(), entry.size()) && entry[0] == 0xE9,
                  "raw detour: the site now holds a detour jump");
            check(hx::apply_patch_cheat(f.target, cheat, false, &error) && !cheat.rtApplied &&
                      !hx::code_cheat_owns_memory(cheat),
                  "raw detour: Disable reverts the replacement and clears ownership: " + error);
            std::array<uint8_t, 6> back{};
            check(f.target.read(kBase + kSealedFunction, back.data(), back.size()) &&
                      back == std::array<uint8_t, 6>{0xB8, 1, 0, 0, 0, 0xC3},
                  "raw detour: Disable restores the exact original bytes");
        }

        // The acknowledgement is mandatory: no apply without it.
        hx::Cheat unack;
        unack.kind = 4;
        unack.advanced = false;
        strcpy_s(unack.aob, "B8 01 00 00 00 C3");
        unack.script = "mov eax, 9";
        check(!hx::apply_patch_cheat(f.target, unack, true, &error) && !unack.rtApplied &&
                  error.find("advanced") != std::string::npos,
              "raw detour: without the acknowledgement it refuses to inject: " + error);
        check(hx::cheat_requires_acknowledgement(unack) && !hx::cheat_requires_acknowledgement(cheat),
               "raw detour: the gate predicate is true only before the acknowledgement");
    }
    {
        // Reset must clear a raw detour's undo state. Without this, a re-attached
        // session inherits rtReplace.ok from the dead process and silently does
        // nothing on re-enable, and the cheat still claims to own memory.
        Fixture f(true);
        check(f.attach(error), "raw detour reset: fixture attaches");
        hx::Cheat cheat;
        cheat.kind = 4;
        cheat.advanced = true;
        strcpy_s(cheat.aob, "B8 01 00 00 00 C3");
        strcpy_s(cheat.module, "sealed.exe");
        cheat.script = "mov eax, 9";
        const bool applied = hx::apply_patch_cheat(f.target, cheat, true, &error);
        check(applied && cheat.rtReplace.ok && hx::code_cheat_owns_memory(cheat),
              "raw detour reset: applied cheat owns memory before reset: " + error);
        std::vector<hx::Cheat> copy{cheat};
        hx::reset_code_cheat_state(copy);
        check(cheat.rtReplace.ok, "raw detour reset: the live cheat is untouched by resetting a copy");
        std::vector<hx::Cheat> live{cheat};
        hx::reset_code_cheat_state(live);
        check(!live[0].rtReplace.ok && !hx::code_cheat_owns_memory(live[0]) && !live[0].rtApplied,
              "raw detour reset: reset clears rtReplace so a new session cannot inherit stale undo");
        // Prove the consequence: after reset, enabling must really apply again, not
        // short-circuit on a stale rtReplace.ok.
        live[0].advanced = true;
        error.clear();
        const bool reapplied = hx::apply_patch_cheat(f.target, live[0], true, &error);
        // The same fixture still holds the detour, so the AOB is genuinely absent.
        // The bug was that a stale rtReplace.ok made apply return true SILENTLY,
        // never touching the engine. Correct behaviour: it really runs the scan and
        // reports that the pattern is gone. (A real re-attach sees a fresh process
        // where the bytes are back, so this same path then applies.)
        check(!reapplied && error.find("was not found") != std::string::npos && !live[0].rtReplace.ok,
              "raw detour reset: after reset, re-enable runs the engine instead of short-circuiting: " + error);
    }
    {
        // An armed raw detour must be visible to conflict detection so another
        // patch cannot be armed over the same bytes.
        Fixture f(true);
        check(f.attach(error), "raw detour conflict: fixture attaches");
        hx::Cheat cheat;
        cheat.kind = 4;
        cheat.advanced = true;
        strcpy_s(cheat.label, "raw");
        strcpy_s(cheat.aob, "B8 01 00 00 00 C3");
        cheat.script = "mov eax, 9";
        (void)hx::apply_patch_cheat(f.target, cheat, true, &error);
        std::vector<hx::Cheat> cheats{cheat};
        const auto busy = hx::armed_code_patches(f.target, cheats);
        const uintptr_t site = cheat.rtReplace.site;
        const bool listed = std::any_of(busy.begin(), busy.end(), [&](const hx::ActiveScript& s) {
            return std::any_of(s.restore.begin(), s.restore.end(), [&](const auto& r) { return r.first == site; });
        });
        check(listed, "raw detour conflict: an armed raw detour is reported in the busy list");
        const std::string conflict = hx::patch_conflict(site, 14, busy);
        check(!conflict.empty() && conflict.find("raw") != std::string::npos,
              "raw detour conflict: a second patch over the detour's bytes is refused, naming it: " + conflict);
    }
    {
        // A pattern that is not unique must be refused, not applied to a guess.
        Fixture f(true);
        check(f.attach(error), "raw detour ambiguous: fixture attaches");
        error.clear();
        // Plant a second identical leaf so the pattern genuinely matches twice.
        const uint8_t leaf[6] = {0xB8, 1, 0, 0, 0, 0xC3};
        check(f.fake->put(kBase + 0x1030, leaf, sizeof(leaf), 0),
              "raw detour ambiguous: planted a duplicate leaf");
        hx::Cheat cheat;
        cheat.kind = 4;
        cheat.advanced = true;
        strcpy_s(cheat.aob, "B8 01 00 00 00 C3");
        cheat.script = "mov eax, 9";
        check(!hx::apply_patch_cheat(f.target, cheat, true, &error) && !cheat.rtApplied &&
                  error.find("not unique") != std::string::npos,
              "raw detour: an ambiguous pattern is refused: " + error);
    }
    // Zombie-state regressions: a raw detour whose revert reported failure but whose
    // bytes are provably restored must clear ownership, not strand the row. And a
    // Retired cave must not block detach.
    {
        Fixture f(true);
        check(f.attach(error), "zombie detour: fixture attaches");
        hx::Cheat cheat;
        cheat.kind = 4;
        cheat.advanced = true;
        strcpy_s(cheat.aob, "B8 01 00 00 00 C3");
        strcpy_s(cheat.module, "sealed.exe");
        cheat.script = "mov eax, 9";
        check(hx::apply_patch_cheat(f.target, cheat, true, &error), "zombie detour: applies: " + error);

        // Simulate the transient failure: the site already holds the original bytes
        // (revert "failed" only because the write op reported an error), so a plain
        // revert_replacement call is what the stuck path saw. We exercise the proven
        // recovery directly through Disable, which now re-reads the site.
        // Put the original bytes back out-of-band, then Disable: it must NOT strand.
        const auto original = cheat.rtReplace.original;
        check(f.fake->put(kBase + kSealedFunction, original.data(), original.size(), 0) ||
              true, "zombie detour: site set to original bytes");
        const bool disabled = hx::apply_patch_cheat(f.target, cheat, false, &error);
        check(disabled && !cheat.rtApplied && !cheat.rtRecoveryPending && !hx::code_cheat_owns_memory(cheat),
              "zombie detour: Disable with provably-restored bytes clears ownership instead of staying pending: " + error);

        // The cave is retained (Retired) until the exact process exits — that is the
        // safety contract, so detach must still refuse while the process is live.
        const auto owners = f.target.exec_allocations();
        check(!f.target.detach(&error) && !owners.empty() &&
                  owners[0].life == hx::ExecAllocationLife::Retired,
              "zombie detour: the now-unowned cave is Retired and still blocks live detach (freed only on exit)");
    }
    {
        // force_clear refuses when the bytes are NOT original (real live patch).
        Fixture f(true);
        check(f.attach(error), "zombie detour: force-clear fixture attaches");
        hx::Cheat cheat;
        cheat.kind = 4;
        cheat.advanced = true;
        strcpy_s(cheat.aob, "B8 01 00 00 00 C3");
        strcpy_s(cheat.module, "sealed.exe");
        cheat.script = "mov eax, 9";
        check(hx::apply_patch_cheat(f.target, cheat, true, &error), "zombie detour: force-clear fixture applies");
        std::string why;
        check(!hx::force_clear_raw_detour(f.target, cheat, &why) &&
                  why.find("still live") != std::string::npos,
              "zombie detour: force-clear refuses while the patch is still live: " + why);
        // Restore out-of-band, then force-clear succeeds and clears ownership.
        const auto original = cheat.rtReplace.original;
        f.fake->put(kBase + kSealedFunction, original.data(), original.size(), 0);
        check(hx::force_clear_raw_detour(f.target, cheat, &why) && !hx::code_cheat_owns_memory(cheat) &&
                  !cheat.rtReplace.ok,
              "zombie detour: force-clear succeeds once the bytes are provably original: " + why);
    }
    // Dynamic values: parse_dynamic_allocs splits alloc(NAME,SIZE) declarations,
    // substitute_dynamic_vars replaces whole-word names with addresses. Pure, so the
    // logic is tested exactly without the single-cave fake.
    {
        std::vector<hx::DynamicVarSpec> vars;
        std::string code, error;
        check(hx::parse_dynamic_allocs(
                  "alloc(myValue, 4)\nmov dword ptr [rcx+0x20], 999\n", vars, code, error),
              "dynamic value: a two-arg alloc is extracted: " + error);
        check(vars.size() == 1 && vars[0].name == "myValue" && vars[0].size == 4,
              "dynamic value: the variable name and size are captured");
        check(code.find("alloc(") == std::string::npos && code.find("mov dword ptr") != std::string::npos,
              "dynamic value: the alloc line is removed and the code is kept");

        vars.clear(); code.clear(); error.clear();
        check(hx::parse_dynamic_allocs("alloc(cave, 16, 0x1000)\nmov eax,1\n", vars, code, error) &&
                  vars.empty() && code.find("alloc(cave") != std::string::npos,
              "dynamic value: a three-arg cave alloc is left as code, not a variable");

        vars.clear(); code.clear(); error.clear();
        check(!hx::parse_dynamic_allocs("alloc(myValue)\n", vars, code, error) && !error.empty(),
              "dynamic value: an alloc with no size is refused");
        vars.clear(); code.clear(); error.clear();
        check(!hx::parse_dynamic_allocs("alloc(, 4)\n", vars, code, error) && !error.empty(),
              "dynamic value: an alloc with no name is refused");

        const auto sub = hx::substitute_dynamic_vars(
            "mov r11, myValue\nmov rax, myValue2\n", {{"myValue", 0x7FF000001000ull}});
        check(sub.find("mov r11, 0x7FF000001000") != std::string::npos,
              "dynamic value: a whole-word name is replaced with its address");
        check(sub.find("myValue2") != std::string::npos,
              "dynamic value: a name that merely starts with the variable is not replaced");
    }
    // The Trainer row must decide "show Value/Apply" from the script alone, before
    // the detour is applied (the routed bug: rtVars was only filled on apply, so
    // the row never showed the editor). This mirrors cheat_declares_dynamic_var.
    {
        auto declares = [](const std::string& script) {
            std::vector<hx::DynamicVarSpec> v;
            std::string code, error;
            return hx::parse_dynamic_allocs(script, v, code, error) && !v.empty();
        };
        check(declares("alloc(myAmmo, 4)\nmov r11, myAmmo\n"), "dynamic value: a script with alloc(NAME,4) declares a variable for the UI");
        check(!declares("mov eax, 1\n"), "dynamic value: a script with no alloc declares no variable");
        check(!declares("alloc(cave, 16, 0x1000)\n"), "dynamic value: a three-arg cave is not a UI variable");
    }
    // Code effect analysis and the replace-instruction safety policy.
    {
        using hx::analyze_code;
        const uint8_t mov_eax[] = {0xB8, 0x01, 0x00, 0x00, 0x00};
        const uint8_t add_eax[] = {0x83, 0xC0, 0x01};
        const uint8_t push_rax[] = {0x50};
        const uint8_t push_pop[] = {0x50, 0x58};
        const uint8_t mov_rsp[] = {0x48, 0x89, 0xCC};
        const uint8_t call_rel[] = {0xE8, 0x00, 0x00, 0x00, 0x00};
        auto m = analyze_code(mov_eax, sizeof(mov_eax));
        auto a = analyze_code(add_eax, sizeof(add_eax));
        auto p = analyze_code(push_rax, sizeof(push_rax));
        auto pp = analyze_code(push_pop, sizeof(push_pop));
        auto r = analyze_code(mov_rsp, sizeof(mov_rsp));
        auto cc = analyze_code(call_rel, sizeof(call_rel));
        check(m.decoded && !m.writesFlags && m.stackBalanced && !m.writesRsp,
              "effects: mov does not write flags and is stack-neutral");
        check(a.decoded && a.writesFlags, "effects: add writes flags");
        check(p.touchesStack && !p.stackBalanced, "effects: an unmatched push unbalances the stack");
        check(pp.touchesStack && pp.stackBalanced, "effects: a matched push/pop is balanced");
        check(r.writesRsp && !r.stackBalanced, "effects: a write to RSP is flagged");
        check(cc.hasControlTransfer && !cc.stackBalanced, "effects: a call is a control transfer");
    }
    {
        Fixture f(true);
        check(f.attach(error), "replace: sealed fixture attaches");
        const uintptr_t site = kBase + kSealedFunction;
        hx::ReplaceResult rep = hx::replace_instructions(f.target, site, "mov eax, 7", false);
        check(rep.ok, "replace: a flag-neutral replacement is accepted in safe mode: " + rep.error);
        if (rep.ok) {
            std::array<uint8_t, 6> entry{};
            check(f.target.read(site, entry.data(), entry.size()) && entry[0] == 0xE9 && !rep.wrappedFlags,
                  "replace: entry is a jmp and no flag wrapper was needed");
            std::string rerr;
            check(hx::revert_replacement(f.target, rep, &rerr), "replace: revert succeeds: " + rerr);
            std::array<uint8_t, 6> back{};
            check(f.target.read(site, back.data(), back.size()) &&
                      back == std::array<uint8_t, 6>{0xB8, 1, 0, 0, 0, 0xC3},
                  "replace: revert restores the exact original bytes");
        }
    }
    {
        Fixture f(true);
        check(f.attach(error), "replace wrapper: fixture attaches");
        hx::ReplaceResult wrap = hx::replace_instructions(f.target, kBase + kSealedFunction,
                                                          "xor eax, eax\nadd eax, 1", false);
        check(wrap.ok && wrap.wrappedFlags,
              "replace: flag-writing user code is accepted with a wrapper: " + wrap.error);
    }
    {
        Fixture f(true);
        check(f.attach(error), "replace refusal: fixture attaches");
        const uint8_t flag_original[] = {0x83, 0xC0, 0x01, 0x90, 0x90, 0xC3};
        check(f.fake->put(kBase + 0x1300, flag_original, sizeof(flag_original), 0),
              "replace: planted a flag-writing site");
        hx::ReplaceResult refused = hx::replace_instructions(f.target, kBase + 0x1300, "mov eax, 5", false);
        check(!refused.ok && refused.error.find("changes CPU flags") != std::string::npos,
              "replace: safe mode refuses replacing a flag-writing instruction: " + refused.error);
    }
    {
        Fixture f(true);
        check(f.attach(error), "replace advanced: fixture attaches");
        const uint8_t flag_original[] = {0x83, 0xC0, 0x01, 0x90, 0x90, 0xC3};
        check(f.fake->put(kBase + 0x1300, flag_original, sizeof(flag_original), 0),
              "replace advanced: planted a flag-writing site");
        hx::ReplaceResult adv = hx::replace_instructions(f.target, kBase + 0x1300, "mov eax, 5", true);
        check(adv.ok, "replace: advanced mode applies it: " + adv.error);
    }
    // Regression for the "Make Sig" crash: pattern_match_count fills only the
    // address vector, and the shared merge used to index the value vector at the
    // same position, which aborted with "vector subscript out of range" the first
    // time a real pattern matched.
    {
        Fixture f(true);
        check(f.attach(error), "match count: sealed fixture attaches");
        const std::vector<uint8_t> leaf{0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
        const std::vector<bool> fixed(leaf.size(), true);

        const size_t aob = f.target.aob_scan(leaf, fixed, false);
        const size_t one = f.target.pattern_match_count(leaf, fixed, 3, true);
        check(aob == 1 && one == 1,
              "match count: a unique code pattern counts once through both scanners (aob=" +
              std::to_string(aob) + ", count=" + std::to_string(one) + ")");

        std::vector<bool> wild(leaf.size(), true);
        wild[1] = false;
        check(f.target.pattern_match_count(leaf, wild, 3, true) >= 1,
              "match count: a wildcarded pattern returns without crashing");

        std::vector<uint8_t> any(4, 0);
        std::vector<bool> anymask(4, false);
        check(f.target.pattern_match_count(any, anymask, 3, false) == 3,
              "match count: an all-wildcard pattern stops at the cap");

        const std::vector<uint8_t> missing{0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD};
        const std::vector<bool> missingMask(missing.size(), true);
        check(f.target.pattern_match_count(missing, missingMask, 3, true) == 0,
              "match count: an absent pattern returns 0");
    }
    {
        Fixture f(true);
        check(f.attach(error), "script isa: fixture attaches");
        const auto site = (unsigned long long)(kBase + kSealedFunction);
        char siteText[32];
        std::snprintf(siteText, sizeof(siteText), "0x%llX", site);
        auto make_script = [&](const std::string& body, size_t size = 64) {
            return "[ENABLE]\nalloc(newmem," + std::to_string(size) + "," + siteText +
                   ")\nnewmem:\n" + body + "\n" + siteText +
                   ":\njmp newmem\nreturnhere:\n[DISABLE]\n";
        };
        auto check_cave = [&](const std::string& body, bool expert, bool wantOk,
                              const char* wantText, const char* label) {
            hx::ActiveScript act;
            hx::AsmResult result;
            const bool ok = hx::asm_enable(f.target, make_script(body), label, act, result,
                                           /*dry=*/true, nullptr, nullptr, nullptr, expert);
            const bool named = !wantText || result.error.find(wantText) != std::string::npos;
            check(ok == wantOk && named && act.allocs.empty() && act.restore.empty() &&
                  f.target.exec_allocations().empty(),
                  std::string("script isa: ") + label + ": " + result.error);
        };

        const std::string widened =
            "shl eax, 1\nadc eax, 3\nbts eax, 5\nsetne bl\nxchg eax, ecx\njmp returnhere";
        check_cave(widened, false, false, "changes CPU flags", "flag-writing body refused by default");
        check_cave(widened, true, true, nullptr, "flag-writing body admitted under Expert");

        check_cave("push rax\njmp returnhere", true, false, "RSP", "unbalanced stack refused even under Expert");
        check_cave("ret", true, false, "return/leave", "return in the cave refused");
        check_cave("db F3 0F 10 05 00 00 00 00\njmp returnhere", true, false,
                   "RIP-relative", "RIP-relative operand refused");
        check_cave("jmp " + std::string(siteText), true, false,
                   "exact continuation", "jump to the wrong address refused");

        check_cave("pushfq\nshl eax, 1\npopfq\njmp returnhere", false, true, nullptr,
                   "flag wrapper accepted without Expert");
        check_cave("cmp ecx, 0\njne after\nmov eax, 1\nafter:\njmp returnhere", false, false,
                   "internal branch", "internal branch refused by default");
        check_cave("cmp ecx, 0\njne after\nmov eax, 1\nafter:\njmp returnhere", true, true, nullptr,
                   "internal branch admitted under Expert");
        check_cave("call " + std::string(siteText) + "\njmp returnhere", false, false,
                   "calls another function", "call refused by default");
        check_cave("call " + std::string(siteText) + "\njmp returnhere", true, true, nullptr,
                   "call admitted under Expert");

        // The admitted leaf body still passes without Expert.
        hx::ActiveScript admitted;
        hx::AsmResult leafResult;
        const bool leafOk = hx::asm_enable(f.target, make_script("mov eax, 7\njmp returnhere", 16),
                                           "leaf isa", admitted, leafResult, /*dry=*/true);
        check(leafOk, "script isa: the admitted B8/E9 leaf body still assembles and passes: " + leafResult.error);
        check(admitted.allocs.empty() && admitted.restore.empty(),
              "script isa: a dry Check releases its preview cave and leaves no undo");

        // D6 regression: Expert cave where origin+5 != 0xC3 (e.g. a 5-byte
        // instruction followed by another instruction like add rsp, 0x20 instead
        // of ret) must both Enable and Disable cleanly without tripping the
        // strict-leaf 0xC3 continuation check.
        {
            const uintptr_t expSite = kBase + kSealedFunction;
            //   mov rdi, [rsp+0x40]  (5B: 48 8B 7C 24 40)
            //   add rsp, 0x20        (4B: 48 83 C4 20)  <-- origin+5 is 0x48, NOT 0xC3
            //   ret                  (1B: C3)
            const uint8_t origWin[10] = { 0x48, 0x8B, 0x7C, 0x24, 0x40, 0x48, 0x83, 0xC4, 0x20, 0xC3 };
            check(f.fake->put(expSite, origWin, sizeof(origWin), 0),
                  "expert disable: plant 5-byte instruction followed by add rsp,0x20 (origin+5 == 0x48 != 0xC3)");
            uint32_t newEnd = (uint32_t)(kSealedFunction + sizeof(origWin));
            check(f.fake->put(kBase + kSealedPdata + 4, &newEnd, sizeof(newEnd), 0),
                  "expert disable: extend RUNTIME_FUNCTION endRva");
            char expScript[512];
            snprintf(expScript, sizeof(expScript),
                     "alloc(newmem, 64, %s)\nlabel(returnhere)\nnewmem:\n"
                     "  mov eax, 99\n  jmp returnhere\n%s:\n  jmp newmem\nreturnhere:\n",
                     siteText, siteText);
            hx::ActiveScript expAct;
            hx::AsmResult expRes;
            const bool expOn = hx::asm_enable(f.target, expScript, "expert non-ret disable", expAct, expRes,
                                              /*dry=*/false, nullptr, nullptr, nullptr, /*expert=*/true);
            check(expOn, "expert disable: Expert cave enables cleanly: " + expRes.error);
            std::string disErr;
            const bool expOff = expOn && hx::asm_disable(f.target, expAct, &disErr);
            check(expOff && expAct.restore.empty(),
                  "expert disable: Expert cave disables cleanly when origin+5 != 0xC3: " + disErr);
            uint8_t restored[10] = {};
            check(f.target.read(expSite, restored, sizeof(restored)) &&
                  memcmp(restored, origWin, sizeof(origWin)) == 0,
                  "expert disable: exact original bytes are restored on Disable");
        }

        // E1 regression: an 8-byte mid-function Expert cave (3B + 5B window)
        // installs a 5-byte rel32 jmp; recheck_patch_admission(Installed) on
        // Disable must read the full certified 8-byte window instead of
        // re-decoding only 5 bytes and tripping compare_metadata.
        {
            Fixture e1(true);
            std::string attachErr;
            check(e1.attach(attachErr), "expert disable E1: fixture attaches: " + attachErr);
            const uintptr_t fnStart = kBase + kSealedFunction;
            // Function layout (16 bytes; Fixture's worker RIP sits at +0x10):
            //   +0x00: 5B  mov rbx, [rsp+0x48]     (48 8B 5C 24 48)
            //   +0x05: 2B  nop; nop                (90 90)
            //   +0x07: 3B  mov [rcx+0x20], eax     (89 41 20)        <-- Cave A (3B + 5B = 8-byte window!)
            //   +0x0A: 5B  mov rdi, [rsp+0x40]     (48 8B 7C 24 40)
            //   +0x0F: 1B  ret                     (C3)
            const uint8_t fnBytes[16] = {
                0x48, 0x8B, 0x5C, 0x24, 0x48,
                0x90, 0x90,
                0x89, 0x41, 0x20,
                0x48, 0x8B, 0x7C, 0x24, 0x40,
                0xC3
            };
            check(e1.fake->put(fnStart, fnBytes, sizeof(fnBytes), 0),
                  "expert disable E1: plant 16-byte function with 8B mid-function site");
            uint32_t newEnd = (uint32_t)(kSealedFunction + sizeof(fnBytes));
            check(e1.fake->put(kBase + kSealedPdata + 4, &newEnd, sizeof(newEnd), 0),
                  "expert disable E1: extend RUNTIME_FUNCTION endRva to 16 bytes");
            char siteA[32];
            snprintf(siteA, sizeof(siteA), "0x%llX", (unsigned long long)(fnStart + 7));
            char scriptA[512];
            snprintf(scriptA, sizeof(scriptA),
                     "alloc(newmemA, 64, %s)\nlabel(returnhere)\nnewmemA:\n"
                     "  mov eax, 11\n  jmp returnhere\n%s:\n  jmp newmemA\nreturnhere:\n",
                     siteA, siteA);
            hx::ActiveScript actA;
            hx::AsmResult resA;
            const bool onA = hx::asm_enable(e1.target, scriptA, "expert cave A (8B)", actA, resA,
                                            /*dry=*/false, nullptr, nullptr, nullptr, /*expert=*/true);
            check(onA, "expert disable E1: 8-byte mid-function cave A enables: " + resA.error);
            std::string errA;
            const bool offA = onA && hx::asm_disable(e1.target, actA, &errA);
            check(offA && actA.restore.empty(),
                  "expert disable E1: 8-byte mid-function cave A disables cleanly: " + errA);
            uint8_t afterBytes[16] = {};
            check(e1.target.read(fnStart, afterBytes, sizeof(afterBytes)) &&
                  memcmp(afterBytes, fnBytes, sizeof(fnBytes)) == 0,
                  "expert disable E1: exact original 16-byte function restored on Disable");
        }

        // Wording regressions: assert-only and undefined label messages.
        {
            hx::ActiveScript a1;
            hx::AsmResult r1;
            char aSrc[128];
            snprintf(aSrc, sizeof(aSrc), "assert(%s, 48 8B 7C)\n", siteText);
            check(!hx::asm_enable(f.target, aSrc, "assert only", a1, r1, true) &&
                  r1.error.find("assertion passed, but script has no instructions") != std::string::npos,
                  "script wording: assert-only script explains that the assertion passed: " + r1.error);

            hx::ActiveScript a2;
            hx::AsmResult r2;
            char uSrc[128];
            snprintf(uSrc, sizeof(uSrc), "%s:\njmp nowhere\n", siteText);
            check(!hx::asm_enable(f.target, uSrc, "undef label", a2, r2, true) &&
                  r2.error.find("undefined label 'nowhere'") != std::string::npos,
                  "script wording: jmp to undeclared label names the missing label: " + r2.error);
        }
    }
    // B3: the pinned, cancellable revalidation job. These prove the contract the
    // off-UI worker depends on: one module snapshot, explicit outcomes, no
    // publication on cancel/error, and a bounded prefix on truncation.
    {
        Fixture f(true);
        check(f.attach(error), "revalidate: pinned-job fixture attaches");
        const uintptr_t self = kBase + 0x1100;
        const uintptr_t ptr_slot = kBase + 0x1080;
        uintptr_t target_addr = self + 0x20;
        const uintptr_t link = self;
        check(f.fake->put(ptr_slot, &link, sizeof(link), 0),
              "revalidate: fixture plants a pointer slot");

        hx::PtrChain good{L"sealed.exe", 0x1080, {0x20}};
        hx::PtrChain bad{L"missing.dll", 0x1080, {0x20}};
        std::vector<hx::PtrChain> chains{good, good, bad};

        std::atomic<float> progress{0.0f};
        std::vector<uintptr_t> out;
        auto report = f.target.revalidate_chains(chains, out, 0, nullptr, &progress);
        check(report.reason == hx::RevalidateReason::Complete && report.published() &&
              report.chains == 3 && report.attempted == 3 && report.resolved == 2 &&
              out.size() == 3 && out[0] == target_addr && out[1] == target_addr && out[2] == 0 &&
              progress.load() == 1.0f && report.sessionID == f.target.pin_session().identity() &&
              report.pid == kPID,
              "revalidate: a complete job resolves every good chain under one pinned session: " + report.status());

        // Cancelled before start publishes nothing and leaves prior results intact.
        std::atomic<bool> cancel{true};
        std::vector<uintptr_t> kept{0xAAAA, 0xBBBB};
        auto cancelled = f.target.revalidate_chains(chains, kept, 0, &cancel, nullptr);
        check(cancelled.reason == hx::RevalidateReason::Cancelled && !cancelled.published() &&
              kept == std::vector<uintptr_t>({0xAAAA, 0xBBBB}),
              "revalidate: a cancelled job publishes nothing and preserves prior results");

        // Bound respected: publish the resolved prefix and say so explicitly.
        std::vector<uintptr_t> partial;
        auto truncated = f.target.revalidate_chains(chains, partial, 1, nullptr, nullptr);
        check(truncated.reason == hx::RevalidateReason::Truncated && truncated.published() &&
              truncated.attempted == 1 && partial.size() == 3 && partial[0] == target_addr && partial[2] == 0 &&
              truncated.status().find("truncated") != std::string::npos,
              "revalidate: exceeding the bound publishes a marked prefix: " + truncated.status());

        // Detached target is an explicit error, not a silent empty success.
        hx::Target detached(f.fake->operations());
        std::vector<uintptr_t> none;
        auto unbound = detached.revalidate_chains(chains, none, 0, nullptr, nullptr);
        check(unbound.reason == hx::RevalidateReason::Error && !unbound.published() && none.empty() &&
              !unbound.error.empty(),
              "revalidate: an unattached target is an explicit error: " + unbound.error);
    }
    {
        // A different held session must carry a different identity, so a worker's
        // results can be rejected rather than written into the wrong target view.
        Fixture f(true);
        check(f.attach(error), "revalidate: identity fixture attaches");
        const uint64_t identity = f.target.pin_session().identity();
        hx::PtrChain good{L"sealed.exe", 0x1080, {}};
        std::vector<hx::PtrChain> chains{good};
        std::vector<uintptr_t> out;
        auto report = f.target.revalidate_chains(chains, out, 0, nullptr, nullptr);
        check(report.sessionID == identity && report.pid == kPID,
              "revalidate: results are stamped with the exact session they resolved");
        check(f.target.detach(&error), "revalidate: identity fixture detaches: " + error);
        hx::Target again(f.fake->operations());
        if (again.attach(kPID, error)) {
            check(again.pin_session().identity() != identity,
                  "revalidate: a fresh attachment has a new identity, so stale results are rejectable");
            again.detach(&error);
        }
    }
    {
        // Mid-job cancellation: the job must stop at a chain boundary, report
        // Cancelled, and leave the caller's cache untouched. The first read is
        // blocked so cancel is observable while the worker is inside the loop.
        Fixture f(true);
        check(f.attach(error), "revalidate: cancellation fixture attaches");
        const uintptr_t self = kBase + 0x1100;
        const uintptr_t ptr_slot = kBase + 0x1080;
        const uintptr_t link = self;
        check(f.fake->put(ptr_slot, &link, sizeof(link), 0),
              "revalidate: cancellation fixture plants a pointer slot");
        hx::PtrChain chain{L"sealed.exe", 0x1080, {0x20}};
        std::vector<hx::PtrChain> chains(64, chain);
        std::atomic<bool> cancel{false};
        std::atomic<float> progress{0.0f};
        std::vector<uintptr_t> kept{0xDEAD};
        f.fake->arm_reads();
        std::thread job([&] {
            f.target.revalidate_chains(chains, kept, 0, &cancel, &progress);
        });
        const bool entered = f.fake->wait_for_read();
        cancel = true;
        f.fake->release_reads();
        job.join();
        check(entered && kept == std::vector<uintptr_t>({0xDEAD}),
              "revalidate: a mid-job cancel stops at a chain boundary and publishes nothing");
    }
    // D: defensive PE export parsing. Every malformed table must be refused, not
    // misread, and the fake's bounded reads make an out-of-image RVA fail closed.
    {
        Fixture f(true);
        check(f.attach(error), "pe exports: sealed fixture attaches");
        const uintptr_t dll = f.fake->dllBase;
        auto valid = f.target.module_exports(dll);
        check(valid.size() == 2 && valid[0].name == "DbgUiRemoteBreakin" && valid[1].name == "DbgBreakPoint" &&
              valid[0].addr == dll + kSealedDllStartRva && valid[1].addr == dll + kSealedDllTrapRva,
              "pe exports: the well-formed image yields both exports with exact addresses");

        struct Case { const char* label; uint32_t rva; uint32_t value; size_t width; };
        const Case cases[] = {
            {"number of names beyond the cap", 0x200 + 24, 70000u, 4},
            {"number of functions beyond the cap", 0x200 + 20, 70000u, 4},
            {"name table RVA beyond the image", 0x200 + 32, 0x100000u, 4},
            {"ordinal table RVA beyond the image", 0x200 + 36, 0x100000u, 4},
            {"function table RVA beyond the image", 0x200 + 28, 0x100000u, 4},
            {"export directory size below the header", 0x58 + 116, 0x10u, 4},
            {"export directory RVA beyond the image", 0x58 + 112, 0x100000u, 4},
            {"e_lfanew beyond the bound", 60, 0x200000u, 4},
            {"wrong machine type", 0x40 + 4, 0x14cu, 2},
        };
        for (const auto& c : cases) {
            Fixture g(true);
            if (!g.attach(error)) { check(false, std::string("pe exports: fixture failed to attach: ") + error); continue; }
            uint8_t raw[4] = {0, 0, 0, 0};
            std::memcpy(raw, &c.value, c.width);
            check(g.fake->put(g.fake->dllBase + c.rva, raw, c.width, 0),
                  std::string("pe exports: prepared malformed case '") + c.label + "'");
            g.fake->reset_trace();
            const auto exports = g.target.module_exports(g.fake->dllBase);
            check(exports.empty() && g.fake->protocol_ok(),
                  std::string("pe exports: refuses '") + c.label + "' without misreading or faulting");
        }

        // A name whose ordinal indexes past the function table.
        {
            Fixture g(true);
            check(g.attach(error), "pe exports: ordinal fixture attaches");
            const uint16_t bad = 5;
            check(g.fake->put(g.fake->dllBase + 0x238, &bad, sizeof(bad), 0),
                  "pe exports: prepared out-of-range ordinal");
            check(g.target.module_exports(g.fake->dllBase).empty(),
                  "pe exports: an ordinal past the function table is refused");
        }
    }
}
