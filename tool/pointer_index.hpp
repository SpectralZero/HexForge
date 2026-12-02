#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace hx {

namespace pointer_index_format {
inline constexpr uint32_t version = 1;
inline constexpr size_t header_bytes = 160;
inline constexpr size_t entry_bytes = 16;
} // namespace pointer_index_format

struct PointerIndexEntry {
    uint64_t value = 0;
    uint64_t slot = 0;
    bool operator==(const PointerIndexEntry&) const = default;
};

// checked is an adapter assertion: identity was obtained from the exact held
// image/session, not a basename or local DLL. hash is the adapter's build digest,
// independent of ASLR; the on-disk FNV-1a checksums detect damage, not forgery.
struct PointerIndexBuildIdentity {
    bool checked = false;
    uint32_t machine = 0; // IMAGE_FILE_MACHINE_I386/AMD64, matching pointer width.
    uint32_t timestamp = 0;
    uint32_t checksum = 0;
    uint64_t image_size = 0;
    std::array<uint8_t, 32> hash{};
    bool operator==(const PointerIndexBuildIdentity&) const = default;
};

struct PointerIndexModule {
    PointerIndexBuildIdentity build;
    std::string name;
    std::string path; // Nonempty, normalized UTF-8; exact matching on rebase.
    uint64_t base = 0;
    uint64_t size = 0;
    std::vector<uint64_t> root_rvas; // Strictly increasing pointer-sized slots.
    bool operator==(const PointerIndexModule&) const = default;
};

struct PointerIndexSnapshot {
    uint32_t pid = 0;
    uint64_t session = 0;
    uint64_t generation = 0;
    uint32_t pointer_width = 0; // 4 or 8, independent of the host architecture.
    std::vector<PointerIndexModule> modules; // Increasing, nonoverlapping bases.
    bool operator==(const PointerIndexSnapshot&) const = default;
};

struct PointerIndexRoot {
    uint32_t module = 0;
    uint64_t rva = 0;
    bool operator==(const PointerIndexRoot&) const = default;
};

struct PointerIndexBudgets {
    uint64_t max_ram_bytes = 16 * 1024 * 1024;
    uint64_t max_entries = 16 * 1024 * 1024; // Input entries, including duplicates.
    uint64_t max_disk_bytes = 1024ull * 1024 * 1024;
    uint64_t max_metadata_bytes = 1024 * 1024;
    uint32_t max_modules = 512;
    uint64_t max_roots = 65536;
    uint64_t chunk_entries = 262144;
};

enum class PointerIndexPhase : uint32_t {
    Collect = 1, Sort, Merge, Validate, Publish, Lookup, Recovery
};

struct PointerIndexCounters {
    uint64_t collected_entries = 0;
    uint64_t stored_entries = 0;
    uint64_t duplicate_entries = 0;
    uint64_t sorted_runs = 0;
    uint64_t merge_passes = 0;
    uint64_t comparisons = 0;
    uint64_t bytes_read = 0;
    uint64_t bytes_written = 0;
    uint64_t peak_ram_bytes = 0;
    uint64_t disk_bytes = 0;
    uint64_t peak_disk_bytes = 0;
    uint32_t open_handles = 0;
    uint32_t peak_open_handles = 0;
    uint32_t temporary_files = 0;
    bool disk_bytes_exact = true; // False for attempted extents/unknown recovery files.
};

enum class PointerIndexOutcome { Complete, Cancelled, Truncated, Error };
enum class PointerIndexError {
    None, InvalidArgument, BudgetExceeded, ProducerFailure, InvalidEntry,
    IoFailure, ShortIo, CorruptHeader, CorruptMetadata, CorruptEntries,
    ChecksumMismatch, WrongTransaction, CleanupPending, ResourceFailure, Closed
};

struct PointerIndexStatus {
    PointerIndexOutcome outcome = PointerIndexOutcome::Error;
    PointerIndexError error = PointerIndexError::InvalidArgument;
    uint32_t system_error = 0;
    bool cleanup_pending = false;
    const char* reason = "no result";
    explicit operator bool() const noexcept {
        return outcome == PointerIndexOutcome::Complete && !cleanup_pending;
    }
};

struct PointerIndexCancellation {
    void* context = nullptr;
    bool (*requested)(void*, PointerIndexPhase, const PointerIndexCounters&) noexcept = nullptr;
};

enum class PointerIndexProduce { More, End, Cancelled, Error };
// next must honor the supplied span BEFORE writing, report its actual count,
// and not retain the span. More with zero entries is an error EXCEPT for the
// empty-span probe at the entry cap (then Truncated). End may include a final
// batch. Producer memory and callback execution time are caller-owned.
struct PointerIndexProducer {
    void* context = nullptr;
    PointerIndexProduce (*next)(void*, std::span<PointerIndexEntry>, size_t&) noexcept = nullptr;
};

enum class PointerIndexOpenMode { CreateExclusive, ReadImmutable, RecoverExclusive };
// Immutable operation table copied into every owner. owner retains callback
// context. Failed close/remove/replace MUST leave ownership unchanged; failed
// open must report any acquired handle. Reads deny writers/deletion for the
// entire handle lifetime. Native synchronous file offsets are <= INT64_MAX.
// Actual transfer counts are required even on false; true short I/O is refused.
// Non-null context requires a retaining owner. Callbacks must not reenter the
// same index/recovery or orphan retry; cancellation callbacks are synchronous.
struct PointerIndexFileOps {
    std::shared_ptr<void> owner;
    void* context = nullptr;
    bool (*open)(void*, const wchar_t*, PointerIndexOpenMode, void*&, uint32_t&) noexcept = nullptr;
    bool (*size)(void*, void*, uint64_t&, uint32_t&) noexcept = nullptr;
    bool (*read)(void*, void*, uint64_t, void*, uint32_t, uint32_t&, uint32_t&) noexcept = nullptr;
    bool (*write)(void*, void*, uint64_t, const void*, uint32_t, uint32_t&, uint32_t&) noexcept = nullptr;
    bool (*resize)(void*, void*, uint64_t, uint32_t&) noexcept = nullptr;
    bool (*flush)(void*, void*, uint32_t&) noexcept = nullptr;
    bool (*close)(void*, void*, uint32_t&) noexcept = nullptr;
    bool (*remove)(void*, const wchar_t*, uint32_t&) noexcept = nullptr;
    bool (*replace)(void*, const wchar_t*, const wchar_t*, uint32_t&) noexcept = nullptr;
    static PointerIndexFileOps win32() noexcept;
};

// Persist this token BEFORE build. Never reuse its nonzero ID, including after
// successful publication. It authorizes recovery of ONLY the four named sibling
// paths. Concurrent operations on the same token are not supported.
struct PointerIndexRecoveryToken {
    std::wstring final_path; // Absolute Win32 file path, stable across recovery.
    uint64_t transaction = 0;
};

struct PointerIndexRecoveryInfo {
    PointerIndexRecoveryToken token;
    PointerIndexPhase phase = PointerIndexPhase::Collect;
    uint32_t pid = 0;
    uint64_t session = 0;
    uint64_t generation = 0;
    bool marker_valid = false;
    bool publication_may_have_completed = false;
};

namespace pointer_index_detail { struct Owner; struct Access; }

// Move-only exact handle/path obligations. retry never deletes final_path.
// Destruction tries cleanup once and retains failures in an intrusive orphan
// list (no allocation on release). retry_pointer_index_orphans drains that list.
class PointerIndexRecovery {
public:
    PointerIndexRecovery() noexcept;
    ~PointerIndexRecovery();
    PointerIndexRecovery(PointerIndexRecovery&&) noexcept;
    PointerIndexRecovery& operator=(PointerIndexRecovery&&) noexcept;
    PointerIndexRecovery(const PointerIndexRecovery&) = delete;
    PointerIndexRecovery& operator=(const PointerIndexRecovery&) = delete;
    bool pending() const noexcept;
    const PointerIndexRecoveryInfo* info() const noexcept;
    PointerIndexCounters counters() const noexcept;
    PointerIndexStatus retry() noexcept;
private:
    friend struct pointer_index_detail::Access;
    pointer_index_detail::Owner* owner_ = nullptr;
};

struct PointerIndexBuildResult {
    PointerIndexStatus status;
    PointerIndexCounters counters;
    bool published = false; // Can be true with marker cleanup debt; never hidden.
    bool recovered_partial = false; // Torn marker or checkpoint before ready publication.
    bool publication_uncertain = false;
    PointerIndexPhase phase = PointerIndexPhase::Collect;
    PointerIndexRecovery recovery;
};

// Captures encoded metadata, token and operation table before calling producer
// or file operations. The adapter still owns exact-session scan coherence.
PointerIndexBuildResult build_pointer_index(const PointerIndexRecoveryToken& token,
    const PointerIndexSnapshot& immutable_snapshot, const PointerIndexProducer& producer,
    const PointerIndexBudgets& budgets = {}, const PointerIndexCancellation& cancel = {},
    const PointerIndexFileOps& ops = PointerIndexFileOps::win32()) noexcept;

// Recovery cleans; it NEVER promotes even a complete staged file. A malformed or
// short marker is explicit partial work, not a valid index. A valid ready marker
// may straddle the atomic rename: publication is then conservatively uncertain.
PointerIndexBuildResult recover_pointer_index(const PointerIndexRecoveryToken& token,
    const PointerIndexFileOps& ops = PointerIndexFileOps::win32()) noexcept;
PointerIndexStatus retry_pointer_index_orphans(PointerIndexCounters& remaining) noexcept;

struct PointerIndexLookupLimits {
    uint64_t max_results = 4096;
    uint64_t max_read_bytes = 1024 * 1024;
    uint64_t max_ram_bytes = 1024 * 1024; // Query buffers; also bounded by open budget.
};

struct PointerIndexLookupResult {
    PointerIndexStatus status;
    PointerIndexCounters counters;
    uint64_t first = 0;
    uint64_t matches = 0;
    bool matches_known = false;
    bool output_committed = false;
};

struct PointerIndexOpenResult;
class PointerIndex {
public:
    PointerIndex() noexcept;
    ~PointerIndex();
    PointerIndex(PointerIndex&&) noexcept;
    PointerIndex& operator=(PointerIndex&&) noexcept;
    PointerIndex(const PointerIndex&) = delete;
    PointerIndex& operator=(const PointerIndex&) = delete;
    bool is_open() const noexcept;
    const PointerIndexSnapshot* snapshot() const noexcept;
    uint64_t entry_count() const noexcept;
    PointerIndexStatus close() noexcept; // Failed close remains retryable here.
    PointerIndexLookupResult lower_bound(uint64_t value, uint64_t& ordinal,
        const PointerIndexLookupLimits& limits = {}, const PointerIndexCancellation& cancel = {}) const noexcept;
    // Inclusive range, including UINT64_MAX. Complete/Truncated may commit a
    // bounded sorted prefix. Error/Cancelled NEVER change output. Truncation
    // during binary search leaves output unchanged (output_committed=false).
    PointerIndexLookupResult range(uint64_t low, uint64_t high,
        std::vector<PointerIndexEntry>& output, const PointerIndexLookupLimits& limits = {},
        const PointerIndexCancellation& cancel = {}) const noexcept;
    PointerIndexStatus root_for_slot(uint64_t slot, PointerIndexRoot& output) const noexcept;
private:
    friend struct pointer_index_detail::Access;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct PointerIndexOpenResult {
    PointerIndexStatus status;
    PointerIndexCounters counters;
    PointerIndex index;
    PointerIndexRecovery recovery;
};

// Streams checksum/order validation in bounded RAM, then keeps an immutable
// held handle. Lookup is disk binary search, not an in-memory full-entry index.
PointerIndexOpenResult open_pointer_index(const std::wstring& path,
    const PointerIndexBudgets& budgets = {}, const PointerIndexCancellation& cancel = {},
    const PointerIndexFileOps& ops = PointerIndexFileOps::win32()) noexcept;

// Recipe metadata only, no remote reads or B2 graph walk. Rebase requires exact
// checked build/name/path/size, unambiguous current module and declared root RVA.
// Output is unchanged on refusal; PID/session/base are intentionally not reused.
PointerIndexStatus rebase_pointer_index_root(const PointerIndexSnapshot& saved,
    const PointerIndexRoot& root, const PointerIndexSnapshot& current,
    uint64_t& slot) noexcept;

// RAM accounting covers component objects and requested buffer/string capacity,
// not caller-owned input/output/producer memory, allocator overhead or OS cache.
// Disk accounting covers transaction-owned logical extents, not prior final
// bytes, filesystem allocation units or free-space reservations. I/O still must
// succeed exactly. One transaction has <=4 file handles/paths; retained orphan
// debt is separately observable and must be retried, not treated as completion.
// Identical (value,slot) pairs are deduplicated. Distinct values at the same slot
// remain distinct: target liveness, scan coherence and digest provenance belong
// to the snapshot/producer adapter, not this file component. Open validates the
// whole file once and requires stable immutable read semantics thereafter.

} // namespace hx
