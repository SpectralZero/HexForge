// snapshot.cpp — snapshot capture, chunked semantic diff, and binary persistence.
// Read-only: every target access goes through TargetSessionPin / Target reads
// and the optional stack probe only queries thread TEB bounds. No writes.
#include "snapshot.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <locale>
#include <sstream>

namespace hx {

namespace {

constexpr char kMagic[8] = {'H', 'X', 'S', 'N', 'A', 'P', '0', '1'};
constexpr uint32_t kFormatVersion = 1;
constexpr size_t kTile = 4096;
constexpr size_t kMaxStoredBytes = 64;
constexpr size_t kSplitEqualRun = 8;

bool read_u32(const std::string& in, size_t& at, uint32_t& out) {
    if (at + 4 > in.size()) return false;
    memcpy(&out, in.data() + at, 4);
    at += 4;
    return true;
}

bool read_u64(const std::string& in, size_t& at, uint64_t& out) {
    if (at + 8 > in.size()) return false;
    memcpy(&out, in.data() + at, 8);
    at += 8;
    return true;
}

bool read_i64(const std::string& in, size_t& at, int64_t& out) {
    uint64_t raw = 0;
    if (!read_u64(in, at, raw)) return false;
    memcpy(&out, &raw, 8);
    return true;
}

bool read_str(const std::string& in, size_t& at, std::string& out, size_t limit) {
    uint32_t n = 0;
    if (!read_u32(in, at, n) || n > limit || at + n > in.size()) return false;
    out.assign(in.data() + at, n);
    at += n;
    return true;
}

void put_u32(std::string& out, uint32_t v) { out.append((const char*)&v, 4); }
void put_u64(std::string& out, uint64_t v) { out.append((const char*)&v, 8); }
void put_i64(std::string& out, int64_t v) { out.append((const char*)&v, 8); }
void put_str(std::string& out, const std::string& s) {
    put_u32(out, (uint32_t)s.size());
    out.append(s);
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

bool is_writable_protect(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    const uint32_t b = protect & 0xFF;
    return b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
           b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
}

// Read-only thread stack bounds probe via Thread32 + NtQueryInformationThread
// (ThreadBasicInformation gives the TEB; TEB+0x08/+0x10 are StackBase/Limit).
// Best-effort: a failure simply yields no stack labels, never a guess.
struct StackProbe {
    std::vector<SnapshotBounds> stacks;
};

StackProbe probe_stacks(uint32_t pid) {
    StackProbe result;
    if (!pid) return result;
    typedef LONG (NTAPI *NtQueryInformationThreadFn)(HANDLE, LONG, PVOID, ULONG, PULONG);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return result;
    auto query = (NtQueryInformationThreadFn)(void*)GetProcAddress(ntdll, "NtQueryInformationThread");
    if (!query) return result;
    HANDLE process = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return result;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        int seen = 0;
        if (Thread32First(snap, &te)) {
            do {
                if (te.th32OwnerProcessID != pid || seen >= 512) continue;
                ++seen;
                HANDLE th = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
                if (!th) continue;
                // THREAD_BASIC_INFORMATION is 48 bytes on x64; pass the full size
                // so NtQueryInformationThread does not reject the buffer length.
                struct ThreadBasic {
                    LONG exitStatus;
                    uint32_t pad;
                    void* teb;
                    uint64_t uniqueProcess;
                    uint64_t uniqueThread;
                    LONG32 priority;
                    LONG32 basePriority;
                    ULONG64 affinityMask;
                } tbi{};
                ULONG returned = 0;
                if (query(th, 0, &tbi, sizeof(tbi), &returned) >= 0 && tbi.teb) {
                    uint64_t tib[2] = {0, 0};
                    if (ReadProcessMemory(process, (const uint8_t*)tbi.teb + 0x08, tib, sizeof(tib), nullptr) &&
                        tib[0] > tib[1] && tib[0] - tib[1] > 0 &&
                        tib[0] - tib[1] <= (512ull << 20)) {
                        // tib[0] = StackBase (high), tib[1] = StackLimit (low)
                        SnapshotBounds b;
                        b.base = (uintptr_t)tib[1];
                        b.size = (size_t)(tib[0] - tib[1]);
                        // Deduplicate identical stack ranges (several threads share one).
                        bool dup = false;
                        for (const auto& existing : result.stacks)
                            if (existing.base == b.base && existing.size == b.size) { dup = true; break; }
                        if (!dup) result.stacks.push_back(b);
                    }
                }
                CloseHandle(th);
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }
    CloseHandle(process);
    return result;
}

const ModuleEntry* find_module(const std::vector<ModuleEntry>& modules, uintptr_t addr) {
    for (const auto& m : modules)
        if (addr >= m.base && addr - m.base < m.size) return &m;
    return nullptr;
}

bool in_stack(const std::vector<SnapshotBounds>& stacks, uintptr_t addr) {
    for (const auto& s : stacks)
        if (addr >= s.base && addr - s.base < s.size) return true;
    return false;
}

bool sane_float32(float v) {
    if (v != v) return false;
    float a = fabsf(v);
    return a > 1e-4f && a < 1e9f;
}

void classify_value(SnapshotChange& c) {
    c.kind = SnapshotValueKind::Other;
    c.delta = 0;
    c.oldNumber = 0;
    c.newNumber = 0;
    if (c.oldBytes.size() != c.newBytes.size()) return;
    const size_t n = c.oldBytes.size();
    if (n == 1) {
        if ((c.oldBytes[0] <= 1) && (c.newBytes[0] <= 1)) {
            c.kind = SnapshotValueKind::Bool;
            c.delta = (int64_t)c.newBytes[0] - (int64_t)c.oldBytes[0];
            c.oldNumber = (double)c.oldBytes[0];
            c.newNumber = (double)c.newBytes[0];
        }
        return;
    }
    if (n == 4) {
        int32_t oi = 0, ni = 0;
        float of = 0, nf = 0;
        memcpy(&oi, c.oldBytes.data(), 4);
        memcpy(&ni, c.newBytes.data(), 4);
        memcpy(&of, c.oldBytes.data(), 4);
        memcpy(&nf, c.newBytes.data(), 4);
        const bool looksFloat = (sane_float32(of) && (oi > 0x100000 || oi < -0x100000)) ||
                                (sane_float32(nf) && (ni > 0x100000 || ni < -0x100000));
        if (looksFloat) {
            c.kind = SnapshotValueKind::Float;
            c.oldNumber = (double)of;
            c.newNumber = (double)nf;
        } else {
            c.kind = SnapshotValueKind::Int;
            c.oldNumber = (double)oi;
            c.newNumber = (double)ni;
            c.delta = (int64_t)ni - (int64_t)oi;
        }
        return;
    }
    if (n == 8) {
        int64_t oi = 0, ni = 0;
        double od = 0, nd = 0;
        memcpy(&oi, c.oldBytes.data(), 8);
        memcpy(&ni, c.newBytes.data(), 8);
        memcpy(&od, c.oldBytes.data(), 8);
        memcpy(&nd, c.newBytes.data(), 8);
        auto sane_double = [](double v) {
            if (v != v) return false;
            double a = fabs(v);
            return a > 1e-6 && a < 1e12;
        };
        const bool looksFloat = (sane_double(od) && (oi > 1000000 || oi < -1000000)) ||
                                (sane_double(nd) && (ni > 1000000 || ni < -1000000));
        if (looksFloat) {
            c.kind = SnapshotValueKind::Float;
            c.oldNumber = od;
            c.newNumber = nd;
        } else {
            c.kind = SnapshotValueKind::Int;
            c.oldNumber = (double)oi;
            c.newNumber = (double)ni;
            c.delta = ni - oi;
        }
    }
}

} // namespace

HostMemoryInfo host_memory_info() {
    HostMemoryInfo info;
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        info.totalBytes = ms.ullTotalPhys;
        info.availBytes = ms.ullAvailPhys;
        info.ok = true;
    }
    return info;
}

size_t recommended_snapshot_cap_bytes(uint64_t totalPhysBytes) {
    if (!totalPhysBytes) return kSnapshotDefaultCap;
    const uint64_t quarter = totalPhysBytes / 4ull;
    const uint64_t maxRec = 8192ull * 1024ull * 1024ull;
    uint64_t rec = quarter < maxRec ? quarter : maxRec;
    if (rec < kSnapshotMinCap) rec = kSnapshotMinCap;
    // Align down to whole MB for clean Settings display.
    rec = (rec / (1024ull * 1024ull)) * (1024ull * 1024ull);
    return (size_t)rec;
}

size_t max_snapshot_cap_bytes(uint64_t totalPhysBytes) {
    const uint64_t floorMax = kSnapshotWarnCap; // 2048 MB
    if (!totalPhysBytes) return (size_t)floorMax;
    const uint64_t half = totalPhysBytes / 2ull;
    uint64_t hi = half < kSnapshotMaxCap ? half : kSnapshotMaxCap;
    if (hi < floorMax) hi = floorMax;
    hi = (hi / (1024ull * 1024ull)) * (1024ull * 1024ull);
    return (size_t)hi;
}

bool snapshot_page_readable(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    const uint32_t b = protect & 0xFF;
    return b == PAGE_READONLY || b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
           b == PAGE_EXECUTE_READ || b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
}

bool snapshot_target_supported(const Target& target, std::string* error) {
    if (!target.attached()) {
        if (error) *error = "attach to a target process first";
        return false;
    }
    std::string why;
    TargetArchitecture arch = target.architecture(&why);
    if (arch == TargetArchitecture::X64) return true;
    if (error) {
        if (arch == TargetArchitecture::X86)
            *error = "32-bit (WOW64) targets are not supported for snapshots; only native x64 targets can be captured";
        else
            *error = why.empty() ? "target architecture could not be confirmed as x64" : why;
    }
    return false;
}

std::wstring snapshot_directory() {
    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    std::wstring base;
    if (n && n < MAX_PATH) base.assign(local, n);
    else base = L".";
    return base + L"\\HexForge\\snapshots\\";
}

std::string snapshot_file_stem(const std::string& name) {
    std::string out;
    for (char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_')
            out.push_back(c);
        else if (c == ' ' || c == '.') out.push_back('_');
        if (out.size() >= 64) break;
    }
    if (out.empty()) out = "snapshot";
    return out;
}

std::string snapshot_default_name(int64_t timestamp) {
    if (timestamp < 0) return "snap";
    time_t t = (time_t)timestamp;
    struct tm tm{};
    if (localtime_s(&tm, &t) != 0) return "snap";
    char b[64] = {};
    if (strftime(b, sizeof(b), "snap-%Y-%m-%d-%H-%M-%S", &tm) == 0) return "snap";
    return b;
}

std::string unique_snapshot_stem(const std::wstring& dir, const std::string& baseStem) {
    const std::string base = snapshot_file_stem(baseStem);
    std::wstring prefix = dir;
    if (!prefix.empty() && prefix.back() != L'\\' && prefix.back() != L'/') prefix.push_back(L'\\');
    for (int n = 1; n <= 999; ++n) {
        const std::string suffix = n == 1 ? std::string() : "-" + std::to_string(n);
        std::string candidate = base;
        if (candidate.size() + suffix.size() > 64) candidate.resize(64 - suffix.size());
        candidate += suffix;
        const std::wstring path = prefix + utf8_to_wide(candidate) + L".hxs";
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return candidate;
    }
    return base;
}

const char* snapshot_group_name(SnapshotGroup group) {
    switch (group) {
        case SnapshotGroup::Module: return "Module";
        case SnapshotGroup::Heap: return "Heap";
        case SnapshotGroup::Stack: return "Stack";
        case SnapshotGroup::Other: return "Other";
    }
    return "Other";
}

const char* snapshot_value_kind_name(SnapshotValueKind kind) {
    switch (kind) {
        case SnapshotValueKind::Bool: return "bool";
        case SnapshotValueKind::Int: return "int";
        case SnapshotValueKind::Float: return "float";
        case SnapshotValueKind::Other: return "other";
    }
    return "other";
}

SnapshotCaptureResult capture_snapshot(const Target& target,
                                       const SnapshotCaptureOptions& options,
                                       std::atomic<bool>* cancel,
                                       std::atomic<float>* progress) {
    SnapshotCaptureResult result;
    std::string unsupported;
    if (!snapshot_target_supported(target, &unsupported)) {
        result.error = unsupported;
        return result;
    }
    TargetSessionPin session = target.pin_session();
    if (!session) { result.error = "target session is no longer available"; return result; }
    if (session.liveness() != TargetLife::Running) {
        result.error = "target is not running";
        return result;
    }
    std::vector<SnapshotBounds> stacks = probe_stacks(session.pid()).stacks;
    std::vector<ModuleEntry> modules;
    if (!session.modules(modules, nullptr, 4096) || modules.empty()) {
        result.error = "could not enumerate target modules";
        return result;
    }
    // Copy the session module list into the snapshot metadata (names in UTF-8
    // via the wide field; persistence converts explicitly).
    result.snapshot.modules = modules;
    result.snapshot.stacks = stacks;

    std::vector<RegionEntry> all;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    uintptr_t addr = (uintptr_t)si.lpMinimumApplicationAddress;
    const uintptr_t limit = (uintptr_t)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi{};
    // Enumerate with VirtualQueryEx through a read-only helper: Target::regions
    // uses the session's own ops and respects liveness; use it when possible.
    all = target.regions();
    (void)mbi; (void)addr; (void)limit;

    const uintptr_t rangeLo = options.scope == SnapshotScope::Range ? options.rangeBase : 0;
    const uintptr_t rangeHi = options.scope == SnapshotScope::Range
        ? (options.rangeSize && options.rangeSize <= UINTPTR_MAX - rangeLo ? rangeLo + options.rangeSize : 0)
        : 0;
    if (options.scope == SnapshotScope::Range && (!options.rangeBase || !options.rangeSize || !rangeHi)) {
        result.error = "range scope needs a nonzero base and size";
        return result;
    }

    std::vector<RegionEntry> selected;
    std::vector<ModuleEntry> moduleScope;
    if (options.scope == SnapshotScope::Module) {
        std::wstring want = utf8_to_wide(options.moduleName);
        for (auto& ch : want) ch = (wchar_t)towlower(ch);
        for (const auto& m : modules) {
            std::wstring name = m.name;
            for (auto& ch : name) ch = (wchar_t)towlower(ch);
            if (want.empty() || name == want) {
                moduleScope.push_back(m);
                selected.push_back({m.base, m.size, PAGE_READONLY, MEM_COMMIT, MEM_IMAGE});
                break;
            }
        }
        if (moduleScope.empty()) {
            result.error = "module not found: " +
                (options.moduleName.empty() ? std::string("(main module)") : options.moduleName);
            return result;
        }
    } else {
        for (const auto& r : all) {
            if (!snapshot_page_readable(r.protect)) continue;
            if (options.scope == SnapshotScope::Writable && !is_writable_protect(r.protect)) continue;
            if (options.scope == SnapshotScope::Range) {
                uintptr_t lo = r.base > rangeLo ? r.base : rangeLo;
                uintptr_t hiReg = r.base + r.size;
                uintptr_t hi = hiReg < rangeHi ? hiReg : rangeHi;
                if (hi <= lo) continue;
                selected.push_back({lo, (size_t)(hi - lo), r.protect, MEM_COMMIT, r.type});
                continue;
            }
            selected.push_back(r);
        }
    }

    // Measure the size first so a whole-process snapshot over the cap is refused
    // with a clear message before any byte is stored.
    uint64_t planned = 0;
    for (const auto& r : selected) {
        if (r.size > (uint64_t)SIZE_MAX - planned) { result.error = "snapshot size overflow"; return result; }
        planned += r.size;
    }
    if (planned > options.capBytes) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "snapshot refused: %.1f MB exceeds the %zu MB cap (raise the cap in Settings)",
                 (double)planned / (1024.0 * 1024.0), options.capBytes / (1024u * 1024u));
        result.error = msg;
        return result;
    }
    // Host RAM pressure gate (ADR-037): refuse before allocating if the capture
    // would consume more than 80% of currently available physical memory.
    {
        uint64_t availRam = options.availRamBytesOverride;
        if (!availRam) {
            const HostMemoryInfo mem = host_memory_info();
            if (mem.ok) availRam = mem.availBytes;
        }
        const uint64_t pressureLimit = (availRam / 5ull) * 4ull;
        if (availRam > 0 && planned > pressureLimit) {
            char msg[320];
            snprintf(msg, sizeof(msg),
                     "snapshot refused: %.1f MB exceeds 80%% of available host RAM (%.1f MB free) - "
                     "use Module, Writable, or Range {base,size} scope instead",
                     (double)planned / (1024.0 * 1024.0), (double)availRam / (1024.0 * 1024.0));
            result.error = msg;
            return result;
        }
    }
    if (selected.size() > kSnapshotMaxRegions) {
        result.error = "snapshot refused: too many memory regions";
        return result;
    }

    Snapshot snap;
    snap.name = options.name.empty() ? "snapshot" : options.name;
    snap.scope = options.scope;
    switch (options.scope) {
        case SnapshotScope::Process: snap.scopeLabel = "all"; break;
        case SnapshotScope::Writable: snap.scopeLabel = "writable"; break;
        case SnapshotScope::Module:
            snap.scopeLabel = "module: " + (options.moduleName.empty()
                ? wide_to_utf8(moduleScope.front().name) : options.moduleName);
            break;
        case SnapshotScope::Range: {
            char b[96];
            snprintf(b, sizeof(b), "range %llX+%zX", (unsigned long long)options.rangeBase, options.rangeSize);
            snap.scopeLabel = b;
            break;
        }
    }
    snap.pid = options.pid ? options.pid : session.pid();
    snap.targetName = options.targetName;
    snap.timestamp = (int64_t)time(nullptr);
    snap.modules = std::move(modules);
    snap.stacks = std::move(stacks);
    if (options.scope == SnapshotScope::Module) snap.modules = moduleScope;
    snap.bytes.reserve((size_t)planned);

    size_t doneBytes = 0;
    std::vector<uint8_t> buffer(256u * 1024u);
    for (const auto& r : selected) {
        if (cancel && cancel->load()) { result.error = "cancelled"; return result; }
        if (snap.bytes.size() + r.size > options.capBytes) {
            result.error = "snapshot exceeded its cap during capture";
            return result;
        }
        const size_t offset = snap.bytes.size();
        snap.bytes.resize(offset + r.size);
        size_t copied = 0;
        // Chunked reads keep each ReadProcessMemory bounded; a partial read
        // leaves zero bytes for the unreadable tail (never fails the capture).
        while (copied < r.size) {
            if (cancel && cancel->load()) { result.error = "cancelled"; return result; }
            const size_t chunk = (std::min)((size_t)buffer.size(), (size_t)r.size - copied);
            if (session.read(r.base + copied, buffer.data(), chunk)) {
                memcpy(snap.bytes.data() + offset + copied, buffer.data(), chunk);
            } else {
                // Try a page-granular fallback to keep the readable pages.
                size_t page = 0;
                const size_t pageSize = 4096;
                while (page < chunk) {
                    const size_t step = (std::min)(pageSize, chunk - page);
                    if (session.read(r.base + copied + page, buffer.data(), step)) {
                        memcpy(snap.bytes.data() + offset + copied + page, buffer.data(), step);
                    } else {
                        snap.partial = true;
                        snap.unreadableBytes += step;
                    }
                    page += step;
                }
            }
            copied += chunk;
            doneBytes += chunk;
            if (progress && planned) progress->store((float)((double)doneBytes / (double)planned));
        }
        SnapshotRegion sr;
        sr.base = r.base;
        sr.size = (uint32_t)r.size;
        sr.type = r.type;
        sr.protect = r.protect;
        sr.offset = offset;
        snap.regions.push_back(sr);
    }
    snap.totalBytes = snap.bytes.size();
    if (progress) progress->store(1.0f);
    result.ok = true;
    result.snapshot = std::move(snap);
    return result;
}

std::vector<SnapshotChange> diff_snapshots(const Snapshot& older, const Snapshot& newer,
                                           size_t maxChanges) {
    std::vector<SnapshotChange> changes;
    const auto& aRegs = older.regions;
    const auto& bRegs = newer.regions;

    auto regionData = [](const Snapshot& s, const SnapshotRegion& r) -> const uint8_t* {
        if (r.offset > s.bytes.size() || r.size > s.bytes.size() - r.offset) return nullptr;
        return s.bytes.data() + r.offset;
    };

    // Two-pointer over address-sorted regions: only overlaps are compared.
    size_t ia = 0, ib = 0;
    while (ia < aRegs.size() && ib < bRegs.size()) {
        const SnapshotRegion& ra = aRegs[ia];
        const SnapshotRegion& rb = bRegs[ib];
        const uintptr_t a0 = ra.base, a1 = a0 + ra.size;
        const uintptr_t b0 = rb.base, b1 = b0 + rb.size;
        if (a1 <= b0) { ++ia; continue; }
        if (b1 <= a0) { ++ib; continue; }
        const uintptr_t lo = a0 > b0 ? a0 : b0;
        const uintptr_t hi = a1 < b1 ? a1 : b1;
        const uint8_t* pa = regionData(older, ra);
        const uint8_t* pb = regionData(newer, rb);
        if (pa && pb && hi > lo) {
            const size_t len = (size_t)(hi - lo);
            const uint8_t* a = pa + (lo - a0);
            const uint8_t* b = pb + (lo - b0);

            // Per-tile memcmp skip; then linear run detection with a merge
            // across tiles for contiguous differing bytes.
            bool open = false;
            SnapshotChange pending;
            uint32_t pendingLen = 0;
            auto flushPending = [&]() {
                if (!open) return;
                if (pendingLen == 0) { open = false; return; }
                SnapshotChange c;
                // Semantic widening: a partial change inside a natural value
                // width (4 or 8 bytes) is presented as the aligned containing
                // word so int/float deltas and first-changed-offset are real.
                size_t width = pendingLen <= 4 ? 4 : (pendingLen <= 8 ? 8 : pendingLen);
                uintptr_t start = pending.addr;
                if (width == 4 || width == 8) {
                    start = pending.addr & ~(uintptr_t)(width - 1);
                    if (start < lo) start = lo;
                    if (start - lo + width > len) {
                        if (start - lo <= len && len - (start - lo) >= 1) width = len - (start - lo);
                        else { start = pending.addr; width = pendingLen; }
                    }
                } else {
                    width = pendingLen;
                }
                const size_t rel = (size_t)(start - lo);
                c.addr = start;
                c.length = (uint32_t)width;
                c.offset = (uint32_t)(pending.addr - start);
                const size_t store = (std::min)((size_t)width, kMaxStoredBytes);
                c.oldBytes.assign(a + rel, a + rel + store);
                c.newBytes.assign(b + rel, b + rel + store);
                const ModuleEntry* m = find_module(newer.modules, c.addr);
                if (m) {
                    c.module = wide_to_utf8(m->name);
                    c.moduleOffset = c.addr - m->base;
                    c.group = SnapshotGroup::Module;
                } else if (in_stack(newer.stacks, c.addr)) {
                    c.group = SnapshotGroup::Stack;
                } else if (ra.type == MEM_PRIVATE) {
                    c.group = SnapshotGroup::Heap;
                } else {
                    c.group = SnapshotGroup::Other;
                }
                classify_value(c);
                if (changes.size() < maxChanges) changes.push_back(std::move(c));
                open = false;
                pendingLen = 0;
            };

            size_t off = 0;
            while (off < len) {
                const size_t tile = (std::min)(kTile, len - off);
                if (memcmp(a + off, b + off, tile) == 0) {
                    if (open) flushPending();
                    off += tile;
                    continue;
                }
                // Diff within this tile, splitting a span of changes only on a
                // run of >= kSplitEqualRun equal bytes. Shorter equal gaps stay
                // inside the span so `length`/old/new bytes cover it exactly.
                size_t i = off;
                const size_t end = off + tile;
                while (i < end) {
                    if (a[i] == b[i]) {
                        size_t j = i;
                        while (j < end && a[j] == b[j] && j - i < kSplitEqualRun) ++j;
                        if (j - i >= kSplitEqualRun) {
                            if (open) flushPending();
                            i = j;
                            continue;
                        }
                        if (open) pendingLen += (uint32_t)(j - i);
                        i = j;
                        continue;
                    }
                    if (!open) {
                        open = true;
                        pending.addr = lo + i;
                        pendingLen = 0;
                    }
                    ++pendingLen;
                    ++i;
                }
                off = end;
            }
            flushPending();
        }
        if (a1 <= b1) ++ia;
        else ++ib;
    }
    // Merge overlapping blocks produced by semantic widening (e.g. a one-byte
    // change at 0x102 widened to 0x100..0x104 overlapping a change at 0x100).
    if (changes.size() > 1) {
        std::vector<SnapshotChange> merged;
        merged.reserve(changes.size());
        for (auto& c : changes) {
            if (!merged.empty()) {
                SnapshotChange& prev = merged.back();
                const uintptr_t prevEnd = prev.addr + prev.length;
                const uintptr_t cEnd = c.addr + c.length;
                if (c.addr < prevEnd && c.addr >= prev.addr) {
                    const uintptr_t newEnd = cEnd > prevEnd ? cEnd : prevEnd;
                    const size_t total = (size_t)(newEnd - prev.addr);
                    const size_t shift = (size_t)(c.addr - prev.addr);
                    if (total <= kMaxStoredBytes && prev.oldBytes.size() >= shift) {
                        prev.oldBytes.resize(total, 0);
                        prev.newBytes.resize(total, 0);
                        for (size_t k = 0; k < c.oldBytes.size() && shift + k < total; ++k) {
                            prev.oldBytes[shift + k] = c.oldBytes[k];
                            prev.newBytes[shift + k] = c.newBytes[k];
                        }
                    }
                    prev.length = (uint32_t)total;
                    classify_value(prev);
                    continue;
                }
            }
            merged.push_back(std::move(c));
        }
        changes.swap(merged);
    }
    return changes;
}

namespace {

void ensure_snapshot_dirs(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    std::wstring dir = path.substr(0, slash + 1);
    std::wstring nested = dir;
    if (!nested.empty() && nested.back() == L'\\') nested.pop_back();
    size_t hexforge = nested.rfind(L"\\HexForge");
    if (hexforge != std::wstring::npos) {
        std::wstring hf = nested.substr(0, hexforge + strlen("\\HexForge"));
        CreateDirectoryW(hf.c_str(), nullptr);
    }
    CreateDirectoryW(nested.c_str(), nullptr);
}

std::string serialize_snapshot_header(const Snapshot& snapshot, uint64_t byteCount) {
    std::string out;
    out.append(kMagic, 8);
    put_u32(out, kFormatVersion);
    put_str(out, snapshot.name);
    put_str(out, snapshot.scopeLabel);
    put_str(out, snapshot.targetName);
    put_u32(out, (uint32_t)snapshot.scope);
    put_u32(out, snapshot.pid);
    put_i64(out, snapshot.timestamp);
    put_u64(out, byteCount);
    put_u32(out, (uint32_t)snapshot.modules.size());
    for (const auto& m : snapshot.modules) {
        put_str(out, wide_to_utf8(m.name));
        put_u64(out, m.base);
        put_u64(out, m.size);
        put_str(out, wide_to_utf8(m.path));
    }
    put_u32(out, (uint32_t)snapshot.stacks.size());
    for (const auto& s : snapshot.stacks) {
        put_u64(out, s.base);
        put_u64(out, s.size);
    }
    put_u32(out, (uint32_t)snapshot.regions.size());
    for (const auto& r : snapshot.regions) {
        put_u64(out, r.base);
        put_u32(out, r.size);
        put_u32(out, r.type);
        put_u32(out, r.protect);
        put_u64(out, r.offset);
    }
    put_u64(out, byteCount);
    return out;
}

bool write_all(HANDLE h, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    size_t done = 0;
    while (done < len) {
        DWORD chunk = (DWORD)(std::min)((size_t)(4u << 20), len - done);
        DWORD put = 0;
        if (!WriteFile(h, p + done, chunk, &put, nullptr) || put != chunk) return false;
        done += put;
    }
    return true;
}

// SEH-guarded copy from a memory-mapped file view so an externally truncated
// or I/O-faulting file returns false instead of terminating the process with
// EXCEPTION_IN_PAGE_ERROR.
bool seh_copy_mapped(void* dst, const void* src, size_t n) noexcept {
    __try {
        memcpy(dst, src, n);
        return true;
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER
                    : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

struct MappedSnapshotFile {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    uint64_t fileSize = 0;
    uint64_t dataOffset = 0;
    uint64_t dataSize = 0;
    DWORD granularity = 65536;
    Snapshot meta;

    // Active sliding view (aligned down to `granularity`).
    const uint8_t* viewBase = nullptr;
    uint64_t viewFileOffset = 0;
    size_t viewLen = 0;

    ~MappedSnapshotFile() { close(); }

    void unmap_view() {
        if (viewBase) {
            UnmapViewOfFile(viewBase);
            viewBase = nullptr;
            viewFileOffset = 0;
            viewLen = 0;
        }
    }

    void close() {
        unmap_view();
        if (mapping) { CloseHandle(mapping); mapping = nullptr; }
        if (file != INVALID_HANDLE_VALUE) { CloseHandle(file); file = INVALID_HANDLE_VALUE; }
    }

    bool open(const std::wstring& path, std::string* error) {
        auto fail = [&](const char* why) { close(); if (error) *error = why; return false; };
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        granularity = si.dwAllocationGranularity ? si.dwAllocationGranularity : 65536u;

        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) return fail("could not open snapshot file");
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 16 ||
            (uint64_t)sz.QuadPart > kSnapshotMaxFileBytes)
            return fail("snapshot file size is invalid or exceeds budget");
        fileSize = (uint64_t)sz.QuadPart;

        // Read header + metadata tables without loading the payload bytes.
        // Header cap: 16 MiB (more than enough for 4096 modules + 65536 regions).
        const size_t hdrCap = (size_t)(std::min)(fileSize, (uint64_t)(16u << 20));
        std::string hdr(hdrCap, '\0');
        size_t gotTotal = 0;
        while (gotTotal < hdrCap) {
            DWORD chunk = (DWORD)(std::min)((size_t)(1u << 20), hdrCap - gotTotal), got = 0;
            if (!ReadFile(file, hdr.data() + gotTotal, chunk, &got, nullptr) || got == 0)
                return fail("incomplete snapshot header read");
            gotTotal += got;
        }

        if (hdr.size() < 16 || memcmp(hdr.data(), kMagic, 8) != 0)
            return fail("not a HexForge snapshot");
        size_t at = 8;
        uint32_t version = 0;
        if (!read_u32(hdr, at, version) || version != kFormatVersion)
            return fail("unsupported snapshot version");
        if (!read_str(hdr, at, meta.name, kSnapshotMaxName)) return fail("invalid snapshot name");
        if (!read_str(hdr, at, meta.scopeLabel, 256)) return fail("invalid snapshot scope");
        if (!read_str(hdr, at, meta.targetName, 512)) return fail("invalid target name");
        uint32_t scope = 0, pid = 0;
        if (!read_u32(hdr, at, scope) || scope > (uint32_t)SnapshotScope::Range)
            return fail("invalid scope");
        meta.scope = (SnapshotScope)scope;
        if (!read_u32(hdr, at, pid)) return fail("invalid pid");
        meta.pid = pid;
        if (!read_i64(hdr, at, meta.timestamp) || meta.timestamp < 0)
            return fail("invalid timestamp");
        uint64_t total = 0;
        if (!read_u64(hdr, at, total)) return fail("invalid size");
        uint32_t moduleCount = 0;
        if (!read_u32(hdr, at, moduleCount) || moduleCount > 4096)
            return fail("invalid module count");
        meta.modules.reserve(moduleCount);
        for (uint32_t i = 0; i < moduleCount; ++i) {
            ModuleEntry m;
            std::string name, mpath;
            uint64_t base = 0, msize = 0;
            if (!read_str(hdr, at, name, 512) || !read_u64(hdr, at, base) ||
                !read_u64(hdr, at, msize) || !read_str(hdr, at, mpath, 4096))
                return fail("truncated module table");
            m.name = utf8_to_wide(name);
            m.base = (uintptr_t)base;
            m.size = (size_t)msize;
            m.path = utf8_to_wide(mpath);
            meta.modules.push_back(std::move(m));
        }
        uint32_t stackCount = 0;
        if (!read_u32(hdr, at, stackCount) || stackCount > 1024)
            return fail("invalid stack count");
        meta.stacks.reserve(stackCount);
        for (uint32_t i = 0; i < stackCount; ++i) {
            uint64_t base = 0, ssize = 0;
            if (!read_u64(hdr, at, base) || !read_u64(hdr, at, ssize))
                return fail("truncated stack table");
            meta.stacks.push_back({(uintptr_t)base, (size_t)ssize});
        }
        uint32_t regionCount = 0;
        if (!read_u32(hdr, at, regionCount) || regionCount > kSnapshotMaxRegions)
            return fail("invalid region count");
        meta.regions.reserve(regionCount);
        uintptr_t prevEnd = 0;
        for (uint32_t i = 0; i < regionCount; ++i) {
            uint64_t base = 0, offset = 0;
            uint32_t rsize = 0, type = 0, protect = 0;
            if (!read_u64(hdr, at, base) || !read_u32(hdr, at, rsize) || !read_u32(hdr, at, type) ||
                !read_u32(hdr, at, protect) || !read_u64(hdr, at, offset))
                return fail("truncated region table");
            if (offset > total || (uint64_t)rsize > total - offset)
                return fail("region outside snapshot bytes");
            if ((uintptr_t)base > UINTPTR_MAX - (uintptr_t)rsize)
                return fail("region address range overflows");
            if (i > 0 && (uintptr_t)base < prevEnd)
                return fail("regions must be address-sorted and non-overlapping");
            prevEnd = (uintptr_t)base + (uintptr_t)rsize;
            SnapshotRegion r;
            r.base = (uintptr_t)base;
            r.size = rsize;
            r.type = type;
            r.protect = protect;
            r.offset = offset;
            meta.regions.push_back(r);
        }
        uint64_t byteCount = 0;
        if (!read_u64(hdr, at, byteCount) || byteCount > kSnapshotMaxFileBytes ||
            byteCount != total || byteCount != fileSize - (uint64_t)at)
            return fail("snapshot bytes are truncated, oversized, or have trailing garbage");

        dataOffset = (uint64_t)at;
        dataSize = byteCount;
        meta.totalBytes = (size_t)(std::min)(byteCount, (uint64_t)SIZE_MAX);

        if (dataSize > 0) {
            mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
            if (!mapping) return fail("could not create read-only file mapping for snapshot");
        }
        return true;
    }

    // Read `len` payload bytes starting at payload offset `payloadOff` into `dst`
    // using a sliding MapViewOfFile window aligned to `dwAllocationGranularity`.
    bool read_payload(uint64_t payloadOff, size_t len, uint8_t* dst, size_t windowBytes,
                      std::string* error) {
        if (len == 0) return true;
        if (payloadOff > dataSize || len > dataSize - payloadOff) {
            if (error) *error = "snapshot read out of bounds";
            return false;
        }
        if (windowBytes < granularity) windowBytes = granularity;
        size_t done = 0;
        while (done < len) {
            const uint64_t filePos = dataOffset + payloadOff + done;
            // Reuse active view if [filePos, filePos + step) is already mapped.
            if (!viewBase || filePos < viewFileOffset || filePos >= viewFileOffset + viewLen) {
                unmap_view();
                const uint64_t aligned = (filePos / granularity) * granularity;
                const uint64_t delta = filePos - aligned;
                const uint64_t remainingFile = fileSize - aligned;
                uint64_t want = delta + (std::max)(windowBytes, len - done);
                if (want > remainingFile) want = remainingFile;
                // Keep individual mapped views bounded to 32 MiB + delta.
                const uint64_t capView = delta + (std::max)(windowBytes, (size_t)(16u << 20));
                if (want > capView) want = capView;
                ULARGE_INTEGER uo{};
                uo.QuadPart = aligned;
                void* p = MapViewOfFile(mapping, FILE_MAP_READ, uo.HighPart, uo.LowPart, (SIZE_T)want);
                if (!p) {
                    if (error) *error = "MapViewOfFile failed (Windows error " + std::to_string(GetLastError()) + ")";
                    return false;
                }
                viewBase = (const uint8_t*)p;
                viewFileOffset = aligned;
                viewLen = (size_t)want;
            }
            const size_t offInView = (size_t)(filePos - viewFileOffset);
            const size_t avail = viewLen - offInView;
            const size_t step = (std::min)(avail, len - done);
            if (!seh_copy_mapped(dst + done, viewBase + offInView, step)) {
                unmap_view();
                if (error) *error = "I/O page error while reading mapped snapshot (file truncated or unreadable)";
                return false;
            }
            done += step;
        }
        return true;
    }
};

void merge_widened_changes(std::vector<SnapshotChange>& changes) {
    if (changes.size() <= 1) return;
    std::vector<SnapshotChange> merged;
    merged.reserve(changes.size());
    for (auto& c : changes) {
        if (!merged.empty()) {
            SnapshotChange& prev = merged.back();
            const uintptr_t prevEnd = prev.addr + prev.length;
            const uintptr_t cEnd = c.addr + c.length;
            if (c.addr < prevEnd && c.addr >= prev.addr) {
                const uintptr_t newEnd = cEnd > prevEnd ? cEnd : prevEnd;
                const size_t total = (size_t)(newEnd - prev.addr);
                const size_t shift = (size_t)(c.addr - prev.addr);
                if (total <= kMaxStoredBytes && prev.oldBytes.size() >= shift) {
                    prev.oldBytes.resize(total, 0);
                    prev.newBytes.resize(total, 0);
                    for (size_t k = 0; k < c.oldBytes.size() && shift + k < total; ++k) {
                        prev.oldBytes[shift + k] = c.oldBytes[k];
                        prev.newBytes[shift + k] = c.newBytes[k];
                    }
                }
                prev.length = (uint32_t)total;
                classify_value(prev);
                continue;
            }
        }
        merged.push_back(std::move(c));
    }
    changes.swap(merged);
}

} // namespace

SnapshotCaptureResult capture_snapshot_to_file(const Target& target,
                                               const SnapshotCaptureOptions& options,
                                               const std::wstring& path,
                                               std::atomic<bool>* cancel,
                                               std::atomic<float>* progress) {
    SnapshotCaptureResult result;
    if (path.empty()) { result.error = "empty snapshot path"; return result; }
    std::string unsupported;
    if (!snapshot_target_supported(target, &unsupported)) {
        result.error = unsupported;
        return result;
    }
    TargetSessionPin session = target.pin_session();
    if (!session) { result.error = "target session is no longer available"; return result; }
    if (session.liveness() != TargetLife::Running) {
        result.error = "target is not running";
        return result;
    }
    std::vector<SnapshotBounds> stacks = probe_stacks(session.pid()).stacks;
    std::vector<ModuleEntry> modules;
    if (!session.modules(modules, nullptr, 4096) || modules.empty()) {
        result.error = "could not enumerate target modules";
        return result;
    }

    const uintptr_t rangeLo = options.scope == SnapshotScope::Range ? options.rangeBase : 0;
    const uintptr_t rangeHi = options.scope == SnapshotScope::Range
        ? (options.rangeSize && options.rangeSize <= UINTPTR_MAX - rangeLo ? rangeLo + options.rangeSize : 0)
        : 0;
    if (options.scope == SnapshotScope::Range && (!options.rangeBase || !options.rangeSize || !rangeHi)) {
        result.error = "range scope needs a nonzero base and size";
        return result;
    }

    std::vector<RegionEntry> selected;
    std::vector<ModuleEntry> moduleScope;
    if (options.scope == SnapshotScope::Module) {
        std::wstring want = utf8_to_wide(options.moduleName);
        for (auto& ch : want) ch = (wchar_t)towlower(ch);
        for (const auto& m : modules) {
            std::wstring name = m.name;
            for (auto& ch : name) ch = (wchar_t)towlower(ch);
            if (want.empty() || name == want) {
                moduleScope.push_back(m);
                selected.push_back({m.base, m.size, PAGE_READONLY, MEM_COMMIT, MEM_IMAGE});
                break;
            }
        }
        if (moduleScope.empty()) {
            result.error = "module not found: " +
                (options.moduleName.empty() ? std::string("(main module)") : options.moduleName);
            return result;
        }
    } else {
        std::vector<RegionEntry> all = target.regions();
        for (const auto& r : all) {
            if (!snapshot_page_readable(r.protect)) continue;
            if (options.scope == SnapshotScope::Writable && !is_writable_protect(r.protect)) continue;
            if (options.scope == SnapshotScope::Range) {
                uintptr_t lo = r.base > rangeLo ? r.base : rangeLo;
                uintptr_t hiReg = r.base + r.size;
                uintptr_t hi = hiReg < rangeHi ? hiReg : rangeHi;
                if (hi <= lo) continue;
                selected.push_back({lo, (size_t)(hi - lo), r.protect, MEM_COMMIT, r.type});
                continue;
            }
            selected.push_back(r);
        }
    }

    // Ensure regions are sorted by base address for HXSNAP01 invariants.
    std::sort(selected.begin(), selected.end(), [](const RegionEntry& a, const RegionEntry& b) {
        return a.base < b.base;
    });

    uint64_t planned = 0;
    for (const auto& r : selected) {
        if (r.size > (uint64_t)UINT32_MAX || r.size > (uint64_t)SIZE_MAX - planned) {
            result.error = "snapshot size overflow";
            return result;
        }
        planned += r.size;
    }
    if (planned > options.capBytes) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "snapshot refused: %.1f MB exceeds the %zu MB cap (raise the cap in Settings)",
                 (double)planned / (1024.0 * 1024.0), options.capBytes / (1024u * 1024u));
        result.error = msg;
        return result;
    }
    if (selected.size() > kSnapshotMaxRegions) {
        result.error = "snapshot refused: too many memory regions";
        return result;
    }

    ensure_snapshot_dirs(path);
    // Check free disk space upfront so a multi-GB capture refuses cleanly before writing.
    {
        size_t slash = path.find_last_of(L"\\/");
        std::wstring dir = slash == std::wstring::npos ? L"." : path.substr(0, slash + 1);
        ULARGE_INTEGER availDisk{};
        if (GetDiskFreeSpaceExW(dir.c_str(), &availDisk, nullptr, nullptr) &&
            availDisk.QuadPart < planned + (16ull << 20)) {
            char msg[256];
            snprintf(msg, sizeof(msg),
                     "snapshot refused: %.1f MB exceeds available disk space (%.1f MB free)",
                     (double)planned / (1024.0 * 1024.0),
                     (double)availDisk.QuadPart / (1024.0 * 1024.0));
            result.error = msg;
            return result;
        }
    }

    Snapshot snap;
    snap.name = options.name.empty() ? "snapshot" : options.name;
    snap.scope = options.scope;
    switch (options.scope) {
        case SnapshotScope::Process: snap.scopeLabel = "all"; break;
        case SnapshotScope::Writable: snap.scopeLabel = "writable"; break;
        case SnapshotScope::Module:
            snap.scopeLabel = "module: " + (options.moduleName.empty()
                ? wide_to_utf8(moduleScope.front().name) : options.moduleName);
            break;
        case SnapshotScope::Range: {
            char b[96];
            snprintf(b, sizeof(b), "range %llX+%zX", (unsigned long long)options.rangeBase, options.rangeSize);
            snap.scopeLabel = b;
            break;
        }
    }
    snap.pid = options.pid ? options.pid : session.pid();
    snap.targetName = options.targetName;
    snap.timestamp = (int64_t)time(nullptr);
    snap.modules = options.scope == SnapshotScope::Module ? moduleScope : std::move(modules);
    snap.stacks = std::move(stacks);
    snap.regions.reserve(selected.size());
    uint64_t runningOff = 0;
    for (const auto& r : selected) {
        SnapshotRegion sr;
        sr.base = r.base;
        sr.size = (uint32_t)r.size;
        sr.type = r.type;
        sr.protect = r.protect;
        sr.offset = runningOff;
        runningOff += r.size;
        snap.regions.push_back(sr);
    }
    snap.totalBytes = (size_t)planned;

    std::string header = serialize_snapshot_header(snap, planned);
    if (header.size() + planned > kSnapshotMaxFileBytes) {
        result.error = "snapshot exceeds the on-disk budget";
        return result;
    }

    std::wstring temp = path + L".tmp";
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        result.error = "could not create snapshot file";
        return result;
    }

    bool ok = write_all(h, header.data(), header.size());
    std::vector<uint8_t> buffer(4u << 20); // fixed 4 MiB streaming buffer
    uint64_t doneBytes = 0;
    for (const auto& r : selected) {
        if (!ok) break;
        if (cancel && cancel->load()) { ok = false; result.error = "cancelled"; break; }
        size_t copied = 0;
        while (copied < r.size) {
            if (cancel && cancel->load()) { ok = false; result.error = "cancelled"; break; }
            const size_t chunk = (std::min)(buffer.size(), r.size - copied);
            if (!session.read(r.base + copied, buffer.data(), chunk)) {
                memset(buffer.data(), 0, chunk);
                size_t page = 0;
                const size_t pageSize = 4096;
                while (page < chunk) {
                    const size_t step = (std::min)(pageSize, chunk - page);
                    if (!session.read(r.base + copied + page, buffer.data() + page, step)) {
                        snap.partial = true;
                        snap.unreadableBytes += step;
                    }
                    page += step;
                }
            }
            if (!write_all(h, buffer.data(), chunk)) {
                ok = false;
                result.error = "snapshot stream write failed (disk full or I/O error)";
                break;
            }
            copied += chunk;
            doneBytes += chunk;
            if (progress && planned) progress->store((float)((double)doneBytes / (double)planned));
        }
    }

    if (ok) FlushFileBuffers(h);
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(temp.c_str());
        if (result.error.empty()) result.error = "snapshot write failed";
        return result;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD code = GetLastError();
        DeleteFileW(temp.c_str());
        result.error = "snapshot rename failed (Windows error " + std::to_string(code) + ")";
        return result;
    }

    if (progress) progress->store(1.0f);
    result.ok = true;
    result.snapshot = std::move(snap); // bytes stays empty — payload is on disk
    return result;
}

bool diff_snapshot_files(const std::wstring& olderPath,
                         const std::wstring& newerPath,
                         std::vector<SnapshotChange>& outChanges,
                         std::string* error,
                         size_t maxChanges,
                         std::atomic<bool>* cancel,
                         std::atomic<float>* progress,
                         std::vector<ModuleEntry>* outNewerModules,
                         size_t windowBytes) {
    outChanges.clear();
    if (error) error->clear();

    MappedSnapshotFile older, newer;
    if (!older.open(olderPath, error)) return false;
    if (!newer.open(newerPath, error)) return false;
    if (outNewerModules) *outNewerModules = newer.meta.modules;

    const auto& aRegs = older.meta.regions;
    const auto& bRegs = newer.meta.regions;

    // Pre-compute total overlapping bytes for accurate progress reporting.
    uint64_t totalOverlap = 0;
    {
        size_t ia = 0, ib = 0;
        while (ia < aRegs.size() && ib < bRegs.size()) {
            const uintptr_t a0 = aRegs[ia].base, a1 = a0 + aRegs[ia].size;
            const uintptr_t b0 = bRegs[ib].base, b1 = b0 + bRegs[ib].size;
            if (a1 <= b0) { ++ia; continue; }
            if (b1 <= a0) { ++ib; continue; }
            const uintptr_t lo = a0 > b0 ? a0 : b0;
            const uintptr_t hi = a1 < b1 ? a1 : b1;
            if (hi > lo) totalOverlap += (uint64_t)(hi - lo);
            if (a1 <= b1) ++ia; else ++ib;
        }
    }

    // Stream each overlapping region span in fixed 1 MiB scratch chunks backed
    // by the 64 KiB-aligned sliding MapViewOfFile windows.
    const size_t chunkCap = (std::max)((size_t)kTile, (std::min)(windowBytes, (size_t)(1u << 20)));
    std::vector<uint8_t> bufA(chunkCap);
    std::vector<uint8_t> bufB(chunkCap);
    uint64_t doneOverlap = 0;

    size_t ia = 0, ib = 0;
    while (ia < aRegs.size() && ib < bRegs.size()) {
        if (cancel && cancel->load()) {
            if (error) *error = "cancelled";
            return false;
        }
        const SnapshotRegion& ra = aRegs[ia];
        const SnapshotRegion& rb = bRegs[ib];
        const uintptr_t a0 = ra.base, a1 = a0 + ra.size;
        const uintptr_t b0 = rb.base, b1 = b0 + rb.size;
        if (a1 <= b0) { ++ia; continue; }
        if (b1 <= a0) { ++ib; continue; }
        const uintptr_t lo = a0 > b0 ? a0 : b0;
        const uintptr_t hi = a1 < b1 ? a1 : b1;

        if (hi > lo) {
            const uint64_t spanLen = (uint64_t)(hi - lo);
            const uint64_t basePayA = ra.offset + (uint64_t)(lo - a0);
            const uint64_t basePayB = rb.offset + (uint64_t)(lo - b0);

            bool open = false;
            uintptr_t pendingAddr = 0;
            uint32_t pendingLen = 0;

            auto flushPending = [&]() -> bool {
                if (!open) return true;
                if (pendingLen == 0) { open = false; return true; }
                size_t width = pendingLen <= 4 ? 4 : (pendingLen <= 8 ? 8 : pendingLen);
                uintptr_t start = pendingAddr;
                if (width == 4 || width == 8) {
                    start = pendingAddr & ~(uintptr_t)(width - 1);
                    if (start < lo) start = lo;
                    if (start - lo + width > spanLen) {
                        if (start - lo <= spanLen && spanLen - (start - lo) >= 1)
                            width = (size_t)(spanLen - (start - lo));
                        else { start = pendingAddr; width = pendingLen; }
                    }
                } else {
                    width = pendingLen;
                }
                const uint64_t rel = (uint64_t)(start - lo);
                const size_t store = (std::min)((size_t)width, kMaxStoredBytes);
                SnapshotChange c;
                c.addr = start;
                c.length = (uint32_t)width;
                c.offset = (uint32_t)(pendingAddr - start);
                c.oldBytes.resize(store);
                c.newBytes.resize(store);
                if (!older.read_payload(basePayA + rel, store, c.oldBytes.data(), windowBytes, error) ||
                    !newer.read_payload(basePayB + rel, store, c.newBytes.data(), windowBytes, error)) {
                    return false;
                }
                const ModuleEntry* m = find_module(newer.meta.modules, c.addr);
                if (m) {
                    c.module = wide_to_utf8(m->name);
                    c.moduleOffset = c.addr - m->base;
                    c.group = SnapshotGroup::Module;
                } else if (in_stack(newer.meta.stacks, c.addr)) {
                    c.group = SnapshotGroup::Stack;
                } else if (ra.type == MEM_PRIVATE) {
                    c.group = SnapshotGroup::Heap;
                } else {
                    c.group = SnapshotGroup::Other;
                }
                classify_value(c);
                if (outChanges.size() < maxChanges) outChanges.push_back(std::move(c));
                open = false;
                pendingLen = 0;
                return true;
            };

            uint64_t off = 0;
            while (off < spanLen) {
                if (cancel && cancel->load()) {
                    if (error) *error = "cancelled";
                    return false;
                }
                const size_t step = (size_t)(std::min)((uint64_t)chunkCap, spanLen - off);
                if (!older.read_payload(basePayA + off, step, bufA.data(), windowBytes, error) ||
                    !newer.read_payload(basePayB + off, step, bufB.data(), windowBytes, error)) {
                    return false;
                }
                size_t pos = 0;
                while (pos < step) {
                    const size_t tile = (std::min)(kTile, step - pos);
                    if (memcmp(bufA.data() + pos, bufB.data() + pos, tile) == 0) {
                        if (open && !flushPending()) return false;
                        pos += tile;
                        continue;
                    }
                    size_t i = pos;
                    const size_t end = pos + tile;
                    while (i < end) {
                        if (bufA[i] == bufB[i]) {
                            size_t j = i;
                            while (j < end && bufA[j] == bufB[j] && j - i < kSplitEqualRun) ++j;
                            if (j - i >= kSplitEqualRun) {
                                if (open && !flushPending()) return false;
                                i = j;
                                continue;
                            }
                            if (open) pendingLen += (uint32_t)(j - i);
                            i = j;
                            continue;
                        }
                        if (!open) {
                            open = true;
                            pendingAddr = lo + off + i;
                            pendingLen = 0;
                        }
                        ++pendingLen;
                        ++i;
                    }
                    pos = end;
                }
                off += step;
                doneOverlap += step;
                if (progress && totalOverlap)
                    progress->store((float)((double)doneOverlap / (double)totalOverlap));
            }
            if (!flushPending()) return false;
        }
        if (a1 <= b1) ++ia; else ++ib;
    }

    merge_widened_changes(outChanges);
    if (progress) progress->store(1.0f);
    return true;
}

void apply_snapshot_labels(std::vector<SnapshotChange>& changes,
                           const std::string& module,
                           const std::vector<SnapshotFieldLabel>& labels) {
    if (module.empty() || labels.empty()) return;
    for (auto& c : changes) {
        if (c.module.empty() || _stricmp(c.module.c_str(), module.c_str()) != 0) continue;
        for (const auto& l : labels) {
            if ((uint64_t)l.offset <= c.moduleOffset &&
                c.moduleOffset < (uint64_t)l.offset + (uint64_t)l.size) {
                c.fieldName = l.name;
                break;
            }
        }
    }
}

void apply_snapshot_layout_labels(std::vector<SnapshotChange>& changes,
                                  uintptr_t base,
                                  const std::vector<SnapshotFieldLabel>& labels) {
    if (!base || labels.empty()) return;
    for (auto& c : changes) {
        if (c.addr < base) continue;
        const uint64_t rel = c.addr - base;
        for (const auto& l : labels) {
            if ((uint64_t)l.offset <= rel && rel < (uint64_t)l.offset + (uint64_t)l.size) {
                c.fieldName = l.name;
                break;
            }
        }
    }
}

std::vector<const SnapshotChange*> filter_changes(const std::vector<SnapshotChange>& changes,
                                                  const SnapshotFilter& filter) {
    std::vector<const SnapshotChange*> out;
    std::string text = filter.text;
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return (char)tolower(ch); });
    std::string field;
    for (char ch : filter.fieldPattern) field.push_back((char)tolower((unsigned char)ch));
    for (const auto& c : changes) {
        if (filter.group >= 0 && (int)c.group != filter.group) continue;
        if (filter.kind >= 0 && (int)c.kind != filter.kind) continue;
        if (filter.useDelta && c.delta != filter.delta) continue;
        if (filter.rangeEnd > filter.rangeBase) {
            if (c.addr < filter.rangeBase || c.addr >= filter.rangeEnd) continue;
        }
        if (!field.empty()) {
            std::string f = c.fieldName;
            std::transform(f.begin(), f.end(), f.begin(),
                           [](unsigned char ch) { return (char)tolower(ch); });
            if (f.find(field) == std::string::npos) continue;
        }
        if (!text.empty()) {
            char ab[32];
            snprintf(ab, sizeof(ab), "%016llX", (unsigned long long)c.addr);
            char mo[32];
            snprintf(mo, sizeof(mo), "%llX", (unsigned long long)c.moduleOffset);
            std::string hay = std::string(ab) + " " + c.module + "+" + mo + " " + c.fieldName +
                              " +" + mo + " " + std::to_string((unsigned long long)c.moduleOffset);
            std::transform(hay.begin(), hay.end(), hay.begin(),
                           [](unsigned char ch) { return (char)tolower(ch); });
            if (hay.find(text) == std::string::npos) continue;
        }
        out.push_back(&c);
    }
    return out;
}

std::string serialize_snapshot(const Snapshot& snapshot) {
    std::string out;
    out.append(kMagic, 8);
    put_u32(out, kFormatVersion);
    put_str(out, snapshot.name);
    put_str(out, snapshot.scopeLabel);
    put_str(out, snapshot.targetName);
    put_u32(out, (uint32_t)snapshot.scope);
    put_u32(out, snapshot.pid);
    put_i64(out, snapshot.timestamp);
    put_u64(out, snapshot.totalBytes);
    put_u32(out, (uint32_t)snapshot.modules.size());
    for (const auto& m : snapshot.modules) {
        put_str(out, wide_to_utf8(m.name));
        put_u64(out, m.base);
        put_u64(out, m.size);
        put_str(out, wide_to_utf8(m.path));
    }
    put_u32(out, (uint32_t)snapshot.stacks.size());
    for (const auto& s : snapshot.stacks) {
        put_u64(out, s.base);
        put_u64(out, s.size);
    }
    put_u32(out, (uint32_t)snapshot.regions.size());
    for (const auto& r : snapshot.regions) {
        put_u64(out, r.base);
        put_u32(out, r.size);
        put_u32(out, r.type);
        put_u32(out, r.protect);
        put_u64(out, r.offset);
    }
    put_u64(out, snapshot.bytes.size());
    out.append((const char*)snapshot.bytes.data(), snapshot.bytes.size());
    return out;
}

bool parse_snapshot(const std::string& bytes, Snapshot& out, std::string* error) {
    auto fail = [&](const char* why) { if (error) *error = why; return false; };
    if (error) error->clear();
    if (bytes.size() < 16 || memcmp(bytes.data(), kMagic, 8) != 0) return fail("not a HexForge snapshot");
    size_t at = 8;
    uint32_t version = 0;
    if (!read_u32(bytes, at, version) || version != kFormatVersion) return fail("unsupported snapshot version");
    Snapshot s;
    if (!read_str(bytes, at, s.name, kSnapshotMaxName)) return fail("invalid snapshot name");
    if (!read_str(bytes, at, s.scopeLabel, 256)) return fail("invalid snapshot scope");
    if (!read_str(bytes, at, s.targetName, 512)) return fail("invalid target name");
    uint32_t scope = 0, pid = 0;
    if (!read_u32(bytes, at, scope) || scope > (uint32_t)SnapshotScope::Range) return fail("invalid scope");
    s.scope = (SnapshotScope)scope;
    if (!read_u32(bytes, at, pid)) return fail("invalid pid");
    s.pid = pid;
    if (!read_i64(bytes, at, s.timestamp) || s.timestamp < 0) return fail("invalid timestamp");
    uint64_t total = 0;
    if (!read_u64(bytes, at, total)) return fail("invalid size");
    uint32_t moduleCount = 0;
    if (!read_u32(bytes, at, moduleCount) || moduleCount > 4096) return fail("invalid module count");
    s.modules.reserve(moduleCount);
    for (uint32_t i = 0; i < moduleCount; ++i) {
        ModuleEntry m;
        std::string name, path;
        uint64_t base = 0, size = 0;
        if (!read_str(bytes, at, name, 512) || !read_u64(bytes, at, base) ||
            !read_u64(bytes, at, size) || !read_str(bytes, at, path, 4096))
            return fail("truncated module table");
        m.name = utf8_to_wide(name);
        m.base = (uintptr_t)base;
        m.size = (size_t)size;
        m.path = utf8_to_wide(path);
        s.modules.push_back(std::move(m));
    }
    uint32_t stackCount = 0;
    if (!read_u32(bytes, at, stackCount) || stackCount > 1024) return fail("invalid stack count");
    s.stacks.reserve(stackCount);
    for (uint32_t i = 0; i < stackCount; ++i) {
        uint64_t base = 0, size = 0;
        if (!read_u64(bytes, at, base) || !read_u64(bytes, at, size)) return fail("truncated stack table");
        s.stacks.push_back({(uintptr_t)base, (size_t)size});
    }
    uint32_t regionCount = 0;
    if (!read_u32(bytes, at, regionCount) || regionCount > kSnapshotMaxRegions)
        return fail("invalid region count");
    s.regions.reserve(regionCount);
    uintptr_t prevEnd = 0;
    for (uint32_t i = 0; i < regionCount; ++i) {
        uint64_t base = 0, offset = 0;
        uint32_t size = 0, type = 0, protect = 0;
        if (!read_u64(bytes, at, base) || !read_u32(bytes, at, size) || !read_u32(bytes, at, type) ||
            !read_u32(bytes, at, protect) || !read_u64(bytes, at, offset))
            return fail("truncated region table");
        if (offset > total || (uint64_t)size > total - offset) return fail("region outside snapshot bytes");
        if ((uintptr_t)base > UINTPTR_MAX - (uintptr_t)size) return fail("region address range overflows");
        if (i > 0 && (uintptr_t)base < prevEnd) return fail("regions must be address-sorted and non-overlapping");
        prevEnd = (uintptr_t)base + (uintptr_t)size;
        SnapshotRegion r;
        r.base = (uintptr_t)base;
        r.size = size;
        r.type = type;
        r.protect = protect;
        r.offset = offset;
        s.regions.push_back(r);
    }
    uint64_t byteCount = 0;
    if (!read_u64(bytes, at, byteCount) || byteCount > kSnapshotMaxFileBytes ||
        byteCount != total || byteCount != bytes.size() - at)
        return fail("snapshot bytes are truncated, oversized, or have trailing garbage");
    s.bytes.assign(bytes.begin() + at, bytes.begin() + at + (size_t)byteCount);
    s.totalBytes = s.bytes.size();
    out = std::move(s);
    return true;
}

static bool write_wide_file(const std::wstring& path, const std::string& data, std::string* error) {
    std::wstring temp = path + L".tmp";
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "could not create snapshot file";
        return false;
    }
    size_t done = 0;
    bool ok = true;
    while (done < data.size()) {
        DWORD chunk = (DWORD)(std::min)((size_t)(1u << 20), data.size() - done);
        DWORD put = 0;
        if (!WriteFile(h, data.data() + done, chunk, &put, nullptr) || put != chunk) { ok = false; break; }
        done += put;
    }
    if (ok) {
        LARGE_INTEGER sz{};
        sz.QuadPart = (LONGLONG)data.size();
        SetFilePointerEx(h, sz, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
        FlushFileBuffers(h);
    }
    CloseHandle(h);
    if (!ok) { DeleteFileW(temp.c_str()); if (error) *error = "snapshot write failed"; return false; }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD code = GetLastError();
        DeleteFileW(temp.c_str());
        if (error) *error = "snapshot rename failed (Windows error " + std::to_string(code) + ")";
        return false;
    }
    return true;
}

bool save_snapshot(const std::wstring& path, const Snapshot& snapshot, std::string* error) {
    if (error) error->clear();
    if (path.empty()) { if (error) *error = "empty snapshot path"; return false; }
    std::wstring dir = path.substr(0, path.find_last_of(L"\\/") + 1);
    if (!dir.empty()) CreateDirectoryW(dir.c_str(), nullptr);
    // Ensure the parent directories exist (LOCALAPPDATA\HexForge\snapshots).
    std::wstring nested = dir;
    if (!nested.empty() && nested.back() == L'\\') nested.pop_back();
    size_t hexforge = nested.rfind(L"\\HexForge");
    if (hexforge != std::wstring::npos) {
        std::wstring hf = nested.substr(0, hexforge + strlen("\\HexForge"));
        CreateDirectoryW(hf.c_str(), nullptr);
        CreateDirectoryW(nested.c_str(), nullptr);
    }
    std::string data = serialize_snapshot(snapshot);
    if (data.empty() || data.size() > kSnapshotMaxFileBytes) {
        if (error) *error = "snapshot exceeds the on-disk budget";
        return false;
    }
    if (!write_wide_file(path, data, error)) return false;
    return true;
}

static bool read_snapshot_raw(const std::wstring& path, size_t limit, std::string& out,
                              std::string* error, bool headerOnly) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "could not open snapshot file";
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || (uint64_t)size.QuadPart > limit) {
        CloseHandle(h);
        if (error) *error = "snapshot file exceeds its budget";
        return false;
    }
    const size_t fileBytes = (size_t)size.QuadPart;
    const size_t want = headerOnly ? (std::min)(fileBytes, (size_t)65536) : fileBytes;
    std::string data(want, '\0');
    size_t done = 0;
    while (done < want) {
        DWORD chunk = (DWORD)(std::min)((size_t)(1u << 20), want - done), got = 0;
        if (!ReadFile(h, data.data() + done, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            if (error) *error = "incomplete snapshot read";
            return false;
        }
        done += got;
    }
    CloseHandle(h);
    out = std::move(data);
    return true;
}

bool load_snapshot(const std::wstring& path, Snapshot& out, std::string* error) {
    std::string data;
    if (!read_snapshot_raw(path, kSnapshotMaxFileBytes, data, error, false)) return false;
    return parse_snapshot(data, out, error);
}

static bool parse_snapshot_header_meta(const std::string& data, SnapshotFileInfo& info) {
    if (data.size() < 16 || memcmp(data.data(), kMagic, 8) != 0) return false;
    size_t at = 8;
    uint32_t version = 0;
    if (!read_u32(data, at, version) || version != kFormatVersion) return false;
    Snapshot s;
    if (!read_str(data, at, s.name, kSnapshotMaxName)) return false;
    if (!read_str(data, at, s.scopeLabel, 256)) return false;
    if (!read_str(data, at, s.targetName, 512)) return false;
    uint32_t scope = 0, pid = 0;
    if (!read_u32(data, at, scope) || !read_u32(data, at, pid)) return false;
    if (!read_i64(data, at, s.timestamp)) return false;
    uint64_t total = 0;
    if (!read_u64(data, at, total)) return false;
    info.name = s.name;
    info.scopeLabel = s.scopeLabel;
    info.bytes = (size_t)(std::min)(total, (uint64_t)SIZE_MAX);
    info.timestamp = s.timestamp;
    return true;
}

std::vector<SnapshotFileInfo> list_snapshot_files(const std::wstring& dir) {
    std::vector<SnapshotFileInfo> out;
    std::wstring pattern = dir + L"*.hxs";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring path = dir + fd.cFileName;
        std::string header;
        std::string err;
        if (!read_snapshot_raw(path, kSnapshotMaxFileBytes, header, &err, true)) continue;
        SnapshotFileInfo info;
        info.path = path;
        if (!parse_snapshot_header_meta(header, info)) continue;
        info.fileSize = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        out.push_back(std::move(info));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const SnapshotFileInfo& a, const SnapshotFileInfo& b) {
        if (a.timestamp != b.timestamp) return a.timestamp > b.timestamp;
        return a.path > b.path;
    });
    return out;
}

bool delete_snapshot_file(const std::wstring& path, std::string* error) {
    if (DeleteFileW(path.c_str())) return true;
    if (error) *error = "could not delete snapshot (Windows error " + std::to_string(GetLastError()) + ")";
    return false;
}

bool rename_snapshot_file(const std::wstring& oldPath, const std::wstring& newPath,
                          std::string* error) {
    if (oldPath == newPath) return true;
    Snapshot snap;
    if (!load_snapshot(oldPath, snap, error)) return false;
    size_t slash = newPath.find_last_of(L"\\/");
    std::string base = wide_to_utf8(slash == std::wstring::npos ? newPath : newPath.substr(slash + 1));
    if (base.size() > 4 && (base.substr(base.size() - 4) == ".hxs")) base.resize(base.size() - 4);
    snap.name = base;
    if (!save_snapshot(newPath, snap, error)) return false;
    std::string ignored;
    delete_snapshot_file(oldPath, &ignored);
    return true;
}

std::string format_snapshot_time(int64_t timestamp) {
    if (timestamp < 0) return "invalid";
    time_t t = (time_t)timestamp;
    struct tm tm{};
    if (localtime_s(&tm, &t) != 0) return "invalid";
    char b[32] = {};
    if (strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm) == 0) return "invalid";
    return b;
}

std::string format_snapshot_size(size_t bytes) {
    char b[32];
    if (bytes >= (1u << 20)) snprintf(b, sizeof(b), "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= (1u << 10)) snprintf(b, sizeof(b), "%.1f KB", (double)bytes / 1024.0);
    else snprintf(b, sizeof(b), "%zu B", bytes);
    return b;
}

} // namespace hx
