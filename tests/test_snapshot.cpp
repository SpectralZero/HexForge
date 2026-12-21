// test_snapshot.cpp — snapshot capture (fake + live self), diff, persistence,
// cap refusal, 32-bit refusal, and diff performance gates (ADR-031).
#include "test_trainer.hpp"
#include "../tool/snapshot.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <vector>
#include <windows.h>

namespace {

constexpr uintptr_t kSnapBase = 0x400000;
constexpr size_t kSnapPage = 0x1000;
constexpr uint32_t kSnapPid = 777;

struct SnapPage {
    uintptr_t base = 0;
    size_t size = kSnapPage;
    DWORD protect = PAGE_READWRITE;
    DWORD type = MEM_PRIVATE;
};

struct SnapFake {
    std::vector<SnapPage> pages;
    std::vector<uint8_t> bytes;
    bool available = true;
    BOOL wow64 = FALSE;
    WORD nativeArch = PROCESSOR_ARCHITECTURE_AMD64;
};

struct SnapFakeState : std::enable_shared_from_this<SnapFakeState> {
    SnapFake fake;
    HANDLE handle = (HANDLE)(uintptr_t)0x5000;
    bool open = false;

    static SnapFakeState& self(void* c) { return *static_cast<SnapFakeState*>(c); }
    static HANDLE open_proc(void* c, DWORD access, BOOL, DWORD pid) noexcept {
        auto& s = self(c);
        if (!s.fake.available || pid != kSnapPid) { SetLastError(ERROR_ACCESS_DENIED); return nullptr; }
        s.open = true;
        return s.handle;
    }
    static BOOL close_handle(void*, HANDLE) noexcept { return TRUE; }
    static DWORD wait_proc(void* c, HANDLE) noexcept {
        auto& s = self(c);
        return s.fake.available ? WAIT_TIMEOUT : WAIT_OBJECT_0;
    }
    static DWORD last_error(void*) noexcept { return GetLastError(); }
    static void sys_info(void*, SYSTEM_INFO* si) noexcept {
        *si = {};
        si->dwPageSize = (DWORD)kSnapPage;
        si->dwAllocationGranularity = 0x10000;
        si->lpMinimumApplicationAddress = (LPVOID)kSnapBase;
        si->lpMaximumApplicationAddress = (LPVOID)(kSnapBase + 0x4000 - 1);
    }
    static void native_info(void* c, SYSTEM_INFO* si) noexcept {
        auto& s = self(c);
        sys_info(c, si);
        si->wProcessorArchitecture = s.fake.nativeArch;
    }
    static SIZE_T query(void* c, HANDLE, LPCVOID a, MEMORY_BASIC_INFORMATION* mbi, SIZE_T n) noexcept {
        auto& s = self(c);
        if (!mbi || n < sizeof(*mbi)) return 0;
        *mbi = {};
        uintptr_t addr = (uintptr_t)a;
        for (const auto& p : s.fake.pages) {
            if (addr >= p.base && addr - p.base < p.size) {
                mbi->BaseAddress = (LPVOID)p.base;
                mbi->RegionSize = p.size;
                mbi->State = MEM_COMMIT;
                mbi->Protect = p.protect;
                mbi->Type = p.type;
                mbi->AllocationBase = (LPVOID)p.base;
                mbi->AllocationProtect = p.protect;
                return sizeof(*mbi);
            }
        }
        mbi->BaseAddress = (LPVOID)(kSnapBase + 0x4000);
        mbi->RegionSize = 0x1000;
        mbi->State = MEM_FREE;
        return sizeof(*mbi);
    }
    static BOOL read_mem(void* c, HANDLE, LPCVOID a, LPVOID out, SIZE_T n, SIZE_T* got) noexcept {
        auto& s = self(c);
        const auto& bytes = s.fake.bytes;
        uintptr_t addr = (uintptr_t)a;
        if (addr < kSnapBase || addr - kSnapBase > bytes.size() || n > bytes.size() - (addr - kSnapBase)) return FALSE;
        memcpy(out, bytes.data() + (addr - kSnapBase), n);
        if (got) *got = n;
        return TRUE;
    }
    static BOOL prot_mem(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD*) noexcept { return FALSE; }
    static BOOL write_mem(void*, HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T*) noexcept { return FALSE; }
    static BOOL flush(void*, HANDLE, LPCVOID, SIZE_T) noexcept { return TRUE; }
    static LPVOID alloc(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD) noexcept { return nullptr; }
    static BOOL free_mem(void*, HANDLE, LPVOID, SIZE_T, DWORD) noexcept { return TRUE; }
    static BOOL wow(void* c, HANDLE, BOOL* out) noexcept {
        *out = self(c).fake.wow64;
        return TRUE;
    }
    static std::vector<hx::ModuleEntry> modules(void*, HANDLE, DWORD) { return {{L"game.exe", kSnapBase, 0x4000, L"game.exe"}}; }

    hx::TargetOps ops() {
        hx::TargetOps o;
        o.context = shared_from_this();
        o.open_process = open_proc;
        o.close_handle = close_handle;
        o.wait_process = wait_proc;
        o.last_error = last_error;
        o.system_info = sys_info;
        o.native_system_info = native_info;
        o.query_memory = query;
        o.protect_memory = prot_mem;
        o.read_memory = read_mem;
        o.write_memory = write_mem;
        o.flush_cache = flush;
        o.alloc_memory = alloc;
        o.free_memory = free_mem;
        o.is_wow64 = wow;
        o.enumerate_modules = modules;
        o.enumerate_modules_checked = [](void* c, HANDLE h, DWORD pid, std::vector<hx::ModuleEntry>& out, size_t cap) {
            if (!cap) return false;
            out = modules(c, h, pid);
            return !out.empty();
        };
        return o;
    }
};

} // namespace

void test_snapshot(const std::wstring& directory,
                   const std::function<void(bool, const std::string&)>& check) {
    // Fake target: three writable pages in one module.
    auto state = std::make_shared<SnapFakeState>();
    for (int i = 0; i < 3; ++i) state->fake.pages.push_back({kSnapBase + (uintptr_t)i * kSnapPage, kSnapPage, PAGE_READWRITE, MEM_PRIVATE});
    state->fake.bytes.assign(3 * kSnapPage, 0x11);
    {
        // a few named values inside the fake image
        int32_t ammo = 30;
        float health = 100.0f;
        memcpy(state->fake.bytes.data() + 0x100, &ammo, 4);
        memcpy(state->fake.bytes.data() + 0x200, &health, 4);
    }
    hx::Target target(state->ops());
    std::string error;
    check(target.attach(kSnapPid, error), "snapshot: fake target attaches: " + error);

    // ARM: capture -> mutate -> capture -> diff.
    {
        hx::SnapshotCaptureOptions opts;
        opts.scope = hx::SnapshotScope::Process;
        opts.capBytes = 64 * 1024;
        opts.name = "before";
        opts.pid = target.pid();
        opts.targetName = "game.exe";
        auto before = hx::capture_snapshot(target, opts);
        check(before.ok && before.snapshot.totalBytes == 3 * kSnapPage,
              "snapshot: whole-process capture reads every readable page");
        check(before.error.empty() && before.snapshot.regions.size() == 3,
              "snapshot: captured region table has one entry per region");

        int32_t newAmmo = 99;
        float newHealth = 42.5f;
        memcpy(state->fake.bytes.data() + 0x100, &newAmmo, 4);
        memcpy(state->fake.bytes.data() + 0x200, &newHealth, 4);
        state->fake.bytes[0x2040] = 0x7E;
        opts.name = "after";
        auto after = hx::capture_snapshot(target, opts);
        check(after.ok, "snapshot: second capture succeeds");

        auto changes = hx::diff_snapshots(before.snapshot, after.snapshot);
        check(changes.size() == 3, "snapshot diff: three changed blocks (two values + one byte)");
        bool foundAmmo = false, foundHealth = false, foundRaw = false;
        for (const auto& c : changes) {
            if (c.addr == kSnapBase + 0x100) {
                foundAmmo = true;
                check(c.kind == hx::SnapshotValueKind::Int && c.delta == 69 && c.length == 4,
                      "snapshot diff: int32 change reports kind, length and delta (kind=" +
                      std::to_string((int)c.kind) + " delta=" + std::to_string((long long)c.delta) +
                      " len=" + std::to_string(c.length) + " old=" + std::to_string((long long)c.oldNumber) +
                      " new=" + std::to_string((long long)c.newNumber) + ")");
                check(c.group == hx::SnapshotGroup::Module && c.module == "game.exe" && c.moduleOffset == 0x100,
                      "snapshot diff: module provenance is module+offset");
            }
            if (c.addr == kSnapBase + 0x200) {
                foundHealth = true;
                check(c.kind == hx::SnapshotValueKind::Float && c.length == 4 && c.offset == 2 &&
                      c.oldNumber == 100.0 && c.newNumber == 42.5f,
                      "snapshot diff: float change reports old/new numbers and first changed offset");
            }
            if (c.addr == kSnapBase + 0x2040) {
                foundRaw = true;
                check(c.length == 4 && c.offset == 0 && c.oldBytes.size() == 4 && c.oldBytes[0] == 0x11 &&
                      c.newBytes[0] == 0x7E && c.newBytes[1] == 0x11,
                      "snapshot diff: raw byte change is widened to its aligned 4-byte word");
            }
        }
        check(foundAmmo && foundHealth && foundRaw, "snapshot diff: every mutation is reported at its address");

        // Filters: delta == 69, range, field pattern, kind.
        hx::SnapshotFilter f;
        f.useDelta = true;
        f.delta = 69;
        auto byDelta = hx::filter_changes(changes, f);
        check(byDelta.size() == 1 && byDelta[0]->addr == kSnapBase + 0x100,
              "snapshot filter: delta == 69 selects only the changed int");
        f = {};
        f.kind = (int)hx::SnapshotValueKind::Float;
        check(hx::filter_changes(changes, f).size() == 1, "snapshot filter: float-only keeps the float change");
        f = {};
        f.rangeBase = kSnapBase + 0x2000;
        f.rangeEnd = kSnapBase + 0x3000;
        check(hx::filter_changes(changes, f).size() == 1, "snapshot filter: range keeps only the address inside it");
        f = {};
        f.text = "game.exe+200";
        check(hx::filter_changes(changes, f).size() == 1, "snapshot filter: module+offset text matches");

        // Semantic field labels: only a known field name is applied.
        std::vector<hx::SnapshotFieldLabel> labels = {{0x100, "ammo", 4}};
        auto labelled = changes;
        hx::apply_snapshot_labels(labelled, "game.exe", labels);
        bool ammoNamed = false, healthUnnamed = true;
        for (const auto& c : labelled) {
            if (c.addr == kSnapBase + 0x100) ammoNamed = c.fieldName == "ammo";
            if (c.addr == kSnapBase + 0x200) healthUnnamed = c.fieldName.empty();
        }
        check(ammoNamed && healthUnnamed,
              "snapshot labels: a known field is labelled; unknown offsets stay unnamed (no guessing)");
        f = {};
        f.fieldPattern = "amm";
        check(hx::filter_changes(labelled, f).size() == 1, "snapshot filter: field-name pattern selects the labelled change");

        // Persistence round trip.
        std::wstring path = directory + L"snapshot-roundtrip.hxs";
        std::string saveErr;
        check(hx::save_snapshot(path, after.snapshot, &saveErr), "snapshot: save to disk succeeds: " + saveErr);
        hx::Snapshot loaded;
        std::string loadErr;
        check(hx::load_snapshot(path, loaded, &loadErr), "snapshot: load from disk succeeds: " + loadErr);
        check(loaded.name == "after" && loaded.scopeLabel == "all" && loaded.pid == kSnapPid &&
              loaded.bytes == after.snapshot.bytes && loaded.regions.size() == 3 &&
              loaded.modules.size() == 1 && loaded.modules[0].name == L"game.exe",
              "snapshot: round trip preserves metadata, modules, regions and bytes");
        auto roundTripDiff = hx::diff_snapshots(before.snapshot, loaded);
        check(roundTripDiff.size() == changes.size(), "snapshot: loaded snapshot diffs identically");
        // Truncated/corrupt persistence is refused.
        {
            std::string raw = hx::serialize_snapshot(after.snapshot);
            hx::Snapshot rejected;
            check(!hx::parse_snapshot(raw.substr(0, raw.size() / 2), rejected),
                  "snapshot: truncated file is refused");
            check(!hx::parse_snapshot("not a snapshot at all", rejected),
                  "snapshot: unknown file is refused");
            hx::Snapshot unchanged = loaded;
            check(!hx::parse_snapshot(raw.substr(0, raw.size() - 8), unchanged) &&
                  unchanged.bytes == loaded.bytes,
                  "snapshot: failed parse leaves the previous snapshot untouched");
            std::string err;
            check(!hx::parse_snapshot(raw + std::string(4, 'Z'), rejected, &err) && !err.empty(),
                  "snapshot: trailing garbage bytes are refused");
            // Crafted address-wrapping region and unsorted regions must be refused.
            {
                hx::Snapshot bad = after.snapshot;
                bad.regions[0].base = UINTPTR_MAX - 8;
                bad.regions[0].size = 16;
                err.clear();
                check(!hx::parse_snapshot(hx::serialize_snapshot(bad), rejected, &err) && !err.empty(),
                      "snapshot: address-wrapping region is refused");
            }
            {
                hx::Snapshot bad = after.snapshot;
                std::swap(bad.regions[0], bad.regions[1]);
                err.clear();
                check(!hx::parse_snapshot(hx::serialize_snapshot(bad), rejected, &err) && !err.empty(),
                      "snapshot: unsorted regions are refused");
            }
            // Invalid timestamps must never crash strftime/localtime_s (0xC0000409 regression).
            check(hx::format_snapshot_time(-1) == "invalid" &&
                  hx::format_snapshot_time(INT64_MAX) == "invalid",
                  "snapshot: out-of-range timestamps format safely without crashing");
        }
        // Auto-generated names are fresh per capture and stems never collide.
        {
            const int64_t now = (int64_t)time(nullptr);
            const std::string a = hx::snapshot_default_name(now);
            const std::string b = hx::snapshot_default_name(now + 1);
            check(a.rfind("snap-", 0) == 0 && a.size() == 24 && hx::snapshot_file_stem(a) == a,
                  "snapshot: default name is a filesystem-safe snap-YYYY-MM-DD-HH-MM-SS stamp");
            check(a != b, "snapshot: default name advances with capture time (not constant)");
            const std::wstring stemDir = directory + L"snapstem\\";
            CreateDirectoryW(stemDir.c_str(), nullptr);
            const std::string s1 = hx::unique_snapshot_stem(stemDir, "same-name");
            check(s1 == "same-name", "snapshot: an unused stem is returned unchanged");
            const std::wstring p1 = stemDir + std::wstring(s1.begin(), s1.end()) + L".hxs";
            HANDLE h = CreateFileW(p1.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            const std::string s2 = hx::unique_snapshot_stem(stemDir, "same-name");
            check(s2 == "same-name-2", "snapshot: a second capture gets a unique -2 stem");
            const std::wstring p2 = stemDir + std::wstring(s2.begin(), s2.end()) + L".hxs";
            h = CreateFileW(p2.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            const std::string s3 = hx::unique_snapshot_stem(stemDir, "same-name");
            check(s3 == "same-name-3" && s3 != s2, "snapshot: a third capture gets a distinct -3 stem");
            DeleteFileW(p1.c_str());
            DeleteFileW(p2.c_str());
            RemoveDirectoryW(stemDir.c_str());
        }
        DeleteFileW(path.c_str());
        auto listed = hx::list_snapshot_files(directory);
        (void)listed;
    }

    // Cap refusal: the whole-process capture is refused before any byte is read.
    {
        hx::SnapshotCaptureOptions opts;
        opts.scope = hx::SnapshotScope::Process;
        opts.capBytes = 4096;
        opts.name = "over-cap";
        auto refused = hx::capture_snapshot(target, opts);
        check(!refused.ok && refused.error.find("exceeds") != std::string::npos &&
              refused.error.find("cap") != std::string::npos,
              "snapshot: whole-process capture over the cap is refused with a clear message");

        // ADR-037: hardware-aware dynamic snapshot cap formulas + RAM pressure check.
        const uint64_t GiB = 1024ull * 1024ull * 1024ull;
        const uint64_t MiB = 1024ull * 1024ull;
        check(hx::recommended_snapshot_cap_bytes(32ull * GiB) == 8192ull * MiB,
              "snapshot: 32 GiB host recommends 8192 MB cap");
        check(hx::recommended_snapshot_cap_bytes(16ull * GiB) == 4096ull * MiB,
              "snapshot: 16 GiB host recommends 4096 MB cap");
        check(hx::recommended_snapshot_cap_bytes(128ull * GiB) == 8192ull * MiB,
              "snapshot: 128 GiB host caps recommended default at 8192 MB");
        check(hx::max_snapshot_cap_bytes(32ull * GiB) == 16384ull * MiB &&
              hx::max_snapshot_cap_bytes(128ull * GiB) == 32768ull * MiB &&
              hx::max_snapshot_cap_bytes(2ull * GiB) == 2048ull * MiB,
              "snapshot: dynamic slider max scales with host RAM [2048..32768 MB]");
        hx::SnapshotCaptureOptions pressureOpts;
        pressureOpts.scope = hx::SnapshotScope::Process;
        pressureOpts.capBytes = 16u * 1024u * 1024u;
        pressureOpts.availRamBytesOverride = 4096; // planned is 2 pages (8192) > 80% of 4096
        pressureOpts.name = "ram-pressure";
        auto pRefused = hx::capture_snapshot(target, pressureOpts);
        check(!pRefused.ok && pRefused.error.find("available host RAM") != std::string::npos,
              "snapshot: capture exceeding 80% of available host RAM is refused with scope advice");
        check(refused.snapshot.bytes.empty(), "snapshot: cap refusal stores no bytes");
    }

    // Scoped captures: writable + range + module.
    {
        hx::SnapshotCaptureOptions opts;
        opts.scope = hx::SnapshotScope::Range;
        opts.rangeBase = kSnapBase + 0x1000;
        opts.rangeSize = 0x800;
        opts.capBytes = 64 * 1024;
        opts.name = "range";
        auto range = hx::capture_snapshot(target, opts);
        check(range.ok && range.snapshot.totalBytes == 0x800 &&
              range.snapshot.regions.size() == 1 && range.snapshot.regions[0].base == kSnapBase + 0x1000,
              "snapshot: range scope captures exactly {base,size}");
        opts.scope = hx::SnapshotScope::Module;
        opts.moduleName = "game.exe";
        opts.name = "module";
        auto mod = hx::capture_snapshot(target, opts);
        check(mod.ok && mod.snapshot.scopeLabel == "module: game.exe" && mod.snapshot.totalBytes == 0x4000,
              "snapshot: module scope captures the named module image");
        opts.moduleName = "missing.exe";
        auto missing = hx::capture_snapshot(target, opts);
        check(!missing.ok && missing.error.find("module not found") != std::string::npos,
              "snapshot: a missing module is refused, not guessed");
        opts.scope = hx::SnapshotScope::Range;
        opts.rangeSize = 0;
        auto badRange = hx::capture_snapshot(target, opts);
        check(!badRange.ok && badRange.error.find("range") != std::string::npos,
              "snapshot: an empty range is refused");
    }

    // 32-bit refusal: a WOW64 target is refused with a clear message.
    {
        state->fake.wow64 = TRUE;
        hx::SnapshotCaptureOptions opts;
        opts.scope = hx::SnapshotScope::Process;
        opts.capBytes = 64 * 1024;
        auto refused = hx::capture_snapshot(target, opts);
        check(!refused.ok && refused.error.find("32-bit") != std::string::npos,
              "snapshot: 32-bit (WOW64) target is refused");
        state->fake.wow64 = FALSE;
    }

    // Read-only proof: the fake refuses write/protect/alloc, and capture still
    // succeeded, so the capture path never called them; target bytes are intact.
    {
        int32_t value = 0;
        memcpy(&value, state->fake.bytes.data() + 0x100, 4);
        check(value == 99, "snapshot: capture leaves target bytes in place (read-only)");
    }

    // Diff performance: 16 MB snapshot with 100 scattered 4-byte changes.
    {
        hx::Snapshot a, b;
        a.name = "perf-a"; b.name = "perf-b";
        a.scope = b.scope = hx::SnapshotScope::Process;
        a.scopeLabel = b.scopeLabel = "all";
        a.timestamp = b.timestamp = 1;
        const size_t total = 16u * 1024u * 1024u;
        a.bytes.assign(total, 0x5A);
        b.bytes = a.bytes;
        hx::SnapshotRegion r;
        r.base = 0x10000000;
        r.size = (uint32_t)total;
        r.type = MEM_PRIVATE;
        r.protect = PAGE_READWRITE;
        r.offset = 0;
        a.regions.push_back(r);
        b.regions.push_back(r);
        a.totalBytes = b.totalBytes = total;
        for (int i = 0; i < 100; ++i) {
            const size_t off = 0x1000 + (size_t)i * 0x19000;
            if (off + 4 <= total) memcpy(b.bytes.data() + off, &i, 4);
        }
        auto t0 = std::chrono::steady_clock::now();
        auto changes = hx::diff_snapshots(a, b);
        auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        check(changes.size() == 100, "snapshot diff: 16 MB/100-change comparison finds exactly 100 blocks");
        check(ms < 4000.0, "snapshot diff: 16 MB comparison is fast (" + std::to_string((int)ms) + " ms)");
    }

    // Large identical buffers: equal tiles are skipped with memcmp (linear).
    {
        hx::Snapshot a, b;
        const size_t total = 8u * 1024u * 1024u;
        a.bytes.assign(total, 0x33);
        b.bytes = a.bytes;
        hx::SnapshotRegion r{0x20000000, (uint32_t)total, MEM_PRIVATE, PAGE_READWRITE, 0};
        a.regions.push_back(r); b.regions.push_back(r);
        auto t0 = std::chrono::steady_clock::now();
        auto changes = hx::diff_snapshots(a, b);
        auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        check(changes.empty() && ms < 2000.0,
              "snapshot diff: identical 8 MB snapshots produce no changes quickly");
    }

    // ADR-038: memory-mapped streaming capture + sliding-window file diff.
    {
        wchar_t tempDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tempDir);
        std::wstring pStream = std::wstring(tempDir) + L"hexforge-mmap-stream-" + std::to_wstring(GetCurrentProcessId()) + L".hxs";
        std::wstring pA = std::wstring(tempDir) + L"hexforge-mmap-a-" + std::to_wstring(GetCurrentProcessId()) + L".hxs";
        std::wstring pB = std::wstring(tempDir) + L"hexforge-mmap-b-" + std::to_wstring(GetCurrentProcessId()) + L".hxs";
        DeleteFileW(pStream.c_str());
        DeleteFileW(pA.c_str());
        DeleteFileW(pB.c_str());

        hx::SnapshotCaptureOptions opts;
        opts.scope = hx::SnapshotScope::Process;
        opts.capBytes = 2u * 1024u * 1024u;
        opts.name = "mmap-stream";
        auto capS = hx::capture_snapshot_to_file(target, opts, pStream);
        hx::Snapshot loadedStream;
        std::string err;
        check(capS.ok && capS.snapshot.bytes.empty() && capS.snapshot.totalBytes > 0 &&
              hx::load_snapshot(pStream, loadedStream, &err) &&
              loadedStream.bytes.size() == capS.snapshot.totalBytes,
              "snapshot(mmap): streaming capture writes directly to disk with empty RAM buffer and valid HXSNAP01");

        // Build two 256 KiB snapshots so the payload crosses multiple 64 KiB
        // dwAllocationGranularity boundaries and sliding windows.
        hx::Snapshot memA, memB;
        memA.name = "mmap-a"; memA.scopeLabel = "all"; memA.timestamp = 1700000000;
        memB.name = "mmap-b"; memB.scopeLabel = "all"; memB.timestamp = 1700000010;
        const size_t bigSize = 256u * 1024u;
        memA.bytes.assign(bigSize, 0x11);
        memA.totalBytes = bigSize;
        memA.regions.push_back({kSnapBase, (uint32_t)bigSize, MEM_PRIVATE, PAGE_READWRITE, 0});
        memB = memA;
        memB.name = "mmap-b";
        int32_t v1 = 42, v2 = 999, v3 = 1337;
        memcpy(memB.bytes.data() + 0x100, &v1, 4);
        memcpy(memB.bytes.data() + 65532, &v2, 4);   // touches 64 KiB boundary
        memcpy(memB.bytes.data() + 131080, &v3, 4);  // past 128 KiB boundary

        check(hx::save_snapshot(pA, memA, &err) && hx::save_snapshot(pB, memB, &err),
              "snapshot(mmap): 256 KiB test snapshots saved cleanly");
        auto expected = hx::diff_snapshots(memA, memB);
        std::vector<hx::SnapshotChange> mapped;
        check(hx::diff_snapshot_files(pA, pB, mapped, &err, hx::kSnapshotMaxChanges,
                                      nullptr, nullptr, nullptr, 65536u),
              "snapshot(mmap): sliding-window diff succeeds across 64 KiB granularity boundaries");
        bool exact = mapped.size() == expected.size() && mapped.size() == 3;
        for (size_t i = 0; exact && i < mapped.size(); ++i) {
            if (mapped[i].addr != expected[i].addr || mapped[i].length != expected[i].length ||
                mapped[i].oldBytes != expected[i].oldBytes || mapped[i].newBytes != expected[i].newBytes)
                exact = false;
        }
        check(exact, "snapshot(mmap): sliding-window file diff matches in-memory diff byte-for-byte");

        // Truncated file is refused cleanly without crashing.
        std::wstring pTrunc = std::wstring(tempDir) + L"hexforge-mmap-trunc-" + std::to_wstring(GetCurrentProcessId()) + L".hxs";
        CopyFileW(pB.c_str(), pTrunc.c_str(), FALSE);
        {
            HANDLE ht = CreateFileW(pTrunc.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (ht != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER cut{};
                cut.QuadPart = 1000;
                SetFilePointerEx(ht, cut, nullptr, FILE_BEGIN);
                SetEndOfFile(ht);
                CloseHandle(ht);
            }
        }
        std::vector<hx::SnapshotChange> badOut;
        std::string truncErr;
        check(!hx::diff_snapshot_files(pA, pTrunc, badOut, &truncErr) && !truncErr.empty(),
              "snapshot(mmap): truncated HXSNAP01 file is refused cleanly");

        // Cancellation deletes .tmp and leaves no destination file.
        std::wstring pCancel = std::wstring(tempDir) + L"hexforge-mmap-cancel-" + std::to_wstring(GetCurrentProcessId()) + L".hxs";
        DeleteFileW(pCancel.c_str());
        std::atomic<bool> cancelFlag{true};
        auto capC = hx::capture_snapshot_to_file(target, opts, pCancel, &cancelFlag);
        check(!capC.ok && capC.error == "cancelled" &&
              GetFileAttributesW(pCancel.c_str()) == INVALID_FILE_ATTRIBUTES &&
              GetFileAttributesW((pCancel + L".tmp").c_str()) == INVALID_FILE_ATTRIBUTES,
              "snapshot(mmap): cancelled streaming capture cleans up .tmp and publishes nothing");

        DeleteFileW(pStream.c_str());
        DeleteFileW(pA.c_str());
        DeleteFileW(pB.c_str());
        DeleteFileW(pTrunc.c_str());
        DeleteFileW(pCancel.c_str());
    }

    target.detach();
}
