// snapshot.hpp — full-process / scoped memory snapshot and semantic diff (ADR-031).
//
// A snapshot is an immutable, read-only capture of readable target memory:
// a list of captured regions plus the bytes that were readable at capture
// time. Comparison is chunked (page-sized tiles, sorted by address) so the
// diff is O(N) in changed data and never O(N^2), and nothing here ever writes
// to, suspends, or debugs the target.
//
// Pure data logic (capture, diff, persistence) lives here so both the Studio
// and hexforge_data_test compile the same code. Target reads go through the
// existing TargetSessionPin (no new process API).
#pragma once

#include "backend.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hx {

// Hardware-aware snapshot cap bounds (ADR-037). Default is computed at startup
// from GlobalMemoryStatusEx: min(totalRAM * 0.25, 8192 MB).
inline constexpr size_t kSnapshotDefaultCap = 200u * 1024u * 1024u;
inline constexpr size_t kSnapshotMinCap = 8u * 1024u * 1024u;
inline constexpr size_t kSnapshotWarnCap = 2048ull * 1024ull * 1024ull;
inline constexpr size_t kSnapshotMaxCap = 32768ull * 1024ull * 1024ull;
inline constexpr size_t kSnapshotMaxName = 96;
inline constexpr size_t kSnapshotMaxRegions = 65536;
inline constexpr size_t kSnapshotMaxChanges = 500000;
inline constexpr size_t kSnapshotMaxFileBytes = kSnapshotMaxCap + 16ull * 1024ull * 1024ull;

struct HostMemoryInfo {
    uint64_t totalBytes = 0;
    uint64_t availBytes = 0;
    bool ok = false;
};

HostMemoryInfo host_memory_info();
size_t recommended_snapshot_cap_bytes(uint64_t totalPhysBytes);
size_t max_snapshot_cap_bytes(uint64_t totalPhysBytes);

enum class SnapshotScope { Process, Module, Writable, Range };

struct SnapshotRegion {
    uintptr_t base = 0;
    uint32_t size = 0;        // captured bytes (fits in 32 bits; a region is page bounded)
    uint32_t type = 0;        // MEM_IMAGE / MEM_PRIVATE / MEM_MAPPED from VirtualQueryEx
    uint32_t protect = 0;
    uint64_t offset = 0;      // offset into the snapshot's byte blob
};

struct SnapshotBounds {
    uintptr_t base = 0;
    size_t size = 0;
};

struct Snapshot {
    std::string name;
    std::string scopeLabel;   // "all", "writable", "module: game.exe", "range 1000+2000"
    SnapshotScope scope = SnapshotScope::Process;
    uint32_t pid = 0;
    std::string targetName;
    int64_t timestamp = 0;    // unix seconds (UTC)
    size_t totalBytes = 0;    // sum of captured region bytes
    bool partial = false;     // true when one or more pages were unreadable mid-capture
    size_t unreadableBytes = 0;
    std::vector<SnapshotRegion> regions;
    std::vector<uint8_t> bytes;   // concatenated region bytes, in region order
    std::vector<ModuleEntry> modules;
    std::vector<SnapshotBounds> stacks;   // thread stack bounds when observable
};

struct SnapshotRegionView {
    uintptr_t base = 0;
    size_t size = 0;
    const uint8_t* data = nullptr;
    uint32_t type = 0;
    uint32_t protect = 0;
};

// A readable slice of a snapshot: no bytes copied until a diff reads them.
struct SnapshotView {
    const Snapshot* snapshot = nullptr;
    size_t regionBegin = 0;   // for scoped diffs
    size_t regionEnd = 0;
};

struct SnapshotCaptureOptions {
    SnapshotScope scope = SnapshotScope::Process;
    std::string moduleName;    // Module scope: empty = main module
    uintptr_t rangeBase = 0;   // Range scope
    size_t rangeSize = 0;
    size_t capBytes = kSnapshotDefaultCap;
    uint64_t availRamBytesOverride = 0; // 0 = query GlobalMemoryStatusEx; non-zero = test override
    std::string name;
    uint32_t pid = 0;
    std::string targetName;
};

struct SnapshotCaptureResult {
    bool ok = false;
    std::string error;         // refusal reason when !ok
    Snapshot snapshot;
};

// True when `protect` is a readable page protection (no guard page).
bool snapshot_page_readable(uint32_t protect);

// Target architecture gate: snapshots require a confirmed x64 target (32-bit
// targets are refused with a clear message). Returns false with `error`.
bool snapshot_target_supported(const Target& target, std::string* error);

// Directory under %LOCALAPPDATA%\HexForge\snapshots\ (created on demand by save).
std::wstring snapshot_directory();

// Safe on-disk stem for a snapshot name (letters, digits, '-', '_').
std::string snapshot_file_stem(const std::string& name);

// Default auto-generated snapshot name for local unix time `timestamp`
// ("snap-YYYY-MM-DD-HH-MM-SS"). Always generated fresh per capture.
std::string snapshot_default_name(int64_t timestamp);

// Make a unique on-disk stem in `dir` for `baseStem`: appends "-2", "-3", ...
// when a file with that stem already exists, so a capture never overwrites an
// earlier snapshot. Keeps the result within the 64-character on-disk limit.
std::string unique_snapshot_stem(const std::wstring& dir, const std::string& baseStem);

// Capture readable memory within the requested scope, bounded by `capBytes`.
// Chunked reads (one region at a time); never writes or suspends. A capture
// larger than the cap is refused before any bytes are stored (whole-process
// size is measured first from the region list). `cancel`/`progress` are
// optional; cancellation returns ok=false with "cancelled".
SnapshotCaptureResult capture_snapshot(const Target& target,
                                       const SnapshotCaptureOptions& options,
                                       std::atomic<bool>* cancel = nullptr,
                                       std::atomic<float>* progress = nullptr);

// Semantic groups for a change address.
enum class SnapshotGroup { Module, Heap, Stack, Other };
const char* snapshot_group_name(SnapshotGroup group);

enum class SnapshotValueKind { Other, Bool, Int, Float };
const char* snapshot_value_kind_name(SnapshotValueKind kind);

struct SnapshotChange {
    uintptr_t addr = 0;
    uint32_t length = 0;          // changed byte count in this contiguous run
    uint32_t offset = 0;          // first changed offset within the block
    std::string module;           // module name when the address is inside one
    uint64_t moduleOffset = 0;
    SnapshotGroup group = SnapshotGroup::Other;
    SnapshotValueKind kind = SnapshotValueKind::Other;
    std::vector<uint8_t> oldBytes;
    std::vector<uint8_t> newBytes;
    std::string fieldName;        // only when a StructLayout has a known field at this offset
    int64_t delta = 0;            // integer delta for int/bool values
    double oldNumber = 0;
    double newNumber = 0;
};

// Compare two snapshots (A = older, B = newer). Only regions captured in both
// are compared; a region present in both is compared page-tile by page-tile,
// then contiguous changed tiles are merged. Runs of differing bytes inside a
// changed tile are split on runs of >= 8 equal bytes. O(total bytes).
std::vector<SnapshotChange> diff_snapshots(const Snapshot& older, const Snapshot& newer,
                                           size_t maxChanges = kSnapshotMaxChanges);

// Optional struct layout overlay for semantic field labels.
struct SnapshotFieldLabel {
    uint32_t offset = 0;
    std::string name;
    size_t size = 4;
};

// Apply known-layout labels to changes whose module+offset matches a field.
// Only labels fields present in `labels`; never invents a field name.
void apply_snapshot_labels(std::vector<SnapshotChange>& changes,
                           const std::string& module,
                           const std::vector<SnapshotFieldLabel>& labels);

// Apply a StructLayout loaded for an object at `base`: a change at address
// base+field.offset (within the field's byte span) gets that field's name.
void apply_snapshot_layout_labels(std::vector<SnapshotChange>& changes,
                                  uintptr_t base,
                                  const std::vector<SnapshotFieldLabel>& labels);

// Filter/query over a change list (used by the diff view and tests).
struct SnapshotFilter {
    std::string text;             // substring on address/module/field name
    int group = -1;               // -1 any, else SnapshotGroup
    int kind = -1;                // -1 any, else SnapshotValueKind
    int64_t delta = 0;            // when useDelta: exact integer delta
    bool useDelta = false;
    uintptr_t rangeBase = 0;
    uintptr_t rangeEnd = 0;
    std::string fieldPattern;     // substring match on fieldName
};

std::vector<const SnapshotChange*> filter_changes(const std::vector<SnapshotChange>& changes,
                                                  const SnapshotFilter& filter);

// Streaming capture directly to an HXSNAP01 file on disk (ADR-038). Uses a
// fixed 4 MiB read buffer instead of buffering the whole capture in RAM, checks
// available disk space upfront, writes atomically via .tmp + MoveFileExW, and
// leaves result.snapshot.bytes empty so multi-GB captures stay low-memory.
SnapshotCaptureResult capture_snapshot_to_file(const Target& target,
                                               const SnapshotCaptureOptions& options,
                                               const std::wstring& path,
                                               std::atomic<bool>* cancel = nullptr,
                                               std::atomic<float>* progress = nullptr);

// Memory-mapped sliding-window diff of two on-disk HXSNAP01 files (ADR-038).
// Uses CreateFileMappingW + MapViewOfFile aligned to dwAllocationGranularity
// (64 KiB) with SEH fault protection so multi-GB diffs keep peak RAM bounded
// (~32-40 MiB). `windowBytes` defaults to 16 MiB (overridable for tests).
bool diff_snapshot_files(const std::wstring& olderPath,
                         const std::wstring& newerPath,
                         std::vector<SnapshotChange>& outChanges,
                         std::string* error = nullptr,
                         size_t maxChanges = kSnapshotMaxChanges,
                         std::atomic<bool>* cancel = nullptr,
                         std::atomic<float>* progress = nullptr,
                         std::vector<ModuleEntry>* outNewerModules = nullptr,
                         size_t windowBytes = 16u * 1024u * 1024u);

// ── persistence ────────────────────────────────────────────────────────────
// Binary format: "HXSNAP01" header, scope/name/pid/target metadata, module
// table, region table, raw bytes. Lengths are bounded; a malformed or
// truncated file is refused without publishing.
std::string serialize_snapshot(const Snapshot& snapshot);
bool parse_snapshot(const std::string& bytes, Snapshot& out, std::string* error = nullptr);
bool save_snapshot(const std::wstring& path, const Snapshot& snapshot, std::string* error = nullptr);
bool load_snapshot(const std::wstring& path, Snapshot& out, std::string* error = nullptr);

struct SnapshotFileInfo {
    std::wstring path;
    std::string name;
    std::string scopeLabel;
    size_t bytes = 0;
    int64_t timestamp = 0;
    uint64_t fileSize = 0;
};

// Enumerate saved snapshots in `dir` (sorted by timestamp descending). Only
// files that pass the header sanity check are listed.
std::vector<SnapshotFileInfo> list_snapshot_files(const std::wstring& dir);

bool delete_snapshot_file(const std::wstring& path, std::string* error = nullptr);
bool rename_snapshot_file(const std::wstring& oldPath, const std::wstring& newPath,
                          std::string* error = nullptr);

// Helpers for UI actions.
std::string format_snapshot_time(int64_t timestamp);
std::string format_snapshot_size(size_t bytes);

} // namespace hx
