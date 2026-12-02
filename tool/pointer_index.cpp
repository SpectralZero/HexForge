#include "pointer_index.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <utility>

namespace hx {
namespace {

constexpr uint64_t kHashSeed = 14695981039346656037ull;
constexpr uint64_t kHashPrime = 1099511628211ull;
constexpr uint64_t kMaxFile = static_cast<uint64_t>(INT64_MAX);
constexpr size_t kWorkHeader = 96;
constexpr size_t kMarkerBytes = 128;
constexpr size_t kModuleHeader = 96;
constexpr size_t kIoBytes = 65536;
constexpr uint64_t kRamAllowance = 4096;
constexpr std::array<uint8_t, 8> kMagic{'H','X','R','P','I','D','X',0};
constexpr std::array<uint8_t, 8> kWorkMagic{'H','X','R','P','W','R','K',0};
constexpr std::array<uint8_t, 8> kMarkerMagic{'H','X','R','P','T','X','N',0};
static_assert(sizeof(PointerIndexEntry) == 16 && offsetof(PointerIndexEntry, slot) == 8);
static_assert(std::endian::native == std::endian::little);

PointerIndexStatus complete() noexcept {
    return {PointerIndexOutcome::Complete, PointerIndexError::None, 0, false, "complete"};
}
PointerIndexStatus error(PointerIndexError code, const char* text, uint32_t system = 0) noexcept {
    return {PointerIndexOutcome::Error, code, system, false, text};
}
struct Failure { PointerIndexStatus status; };
[[noreturn]] void refuse(PointerIndexError code, const char* text, uint32_t system = 0) {
    throw Failure{error(code, text, system)};
}
void add_counter(uint64_t& value, uint64_t amount) noexcept {
    value = amount > UINT64_MAX - value ? UINT64_MAX : value + amount;
}
uint64_t sum(uint64_t a, uint64_t b, PointerIndexError code = PointerIndexError::BudgetExceeded) {
    if (b > UINT64_MAX - a) refuse(code, "byte/count addition overflow");
    return a + b;
}
uint64_t product(uint64_t a, uint64_t b, PointerIndexError code = PointerIndexError::BudgetExceeded) {
    if (a && b > UINT64_MAX / a) refuse(code, "byte/count multiplication overflow");
    return a * b;
}
uint64_t hash_bytes(uint64_t hash, const void* data, size_t size) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * kHashPrime;
    return hash;
}
void put32(uint8_t* p, uint32_t value) noexcept {
    for (size_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
}
void put64(uint8_t* p, uint64_t value) noexcept {
    for (size_t i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
}
uint32_t get32(const uint8_t* p) noexcept {
    uint32_t value = 0;
    for (size_t i = 0; i < 4; ++i) value |= static_cast<uint32_t>(p[i]) << (8 * i);
    return value;
}
uint64_t get64(const uint8_t* p) noexcept {
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) value |= static_cast<uint64_t>(p[i]) << (8 * i);
    return value;
}
uint64_t fingerprint_entries(uint64_t hash, const PointerIndexEntry* entries, size_t count, uint64_t first) noexcept {
    // Ordinal-bound, order-independent checksum checks the bytes ACTUALLY read
    // by interleaved merge cursors, not only a prior sequential validation pass.
    for (size_t i = 0; i < count; ++i) {
        std::array<uint8_t, 8> ordinal{}; put64(ordinal.data(), first + i);
        hash ^= hash_bytes(hash_bytes(kHashSeed, ordinal.data(), ordinal.size()), entries + i, 16);
    }
    return hash;
}
bool zeros(const uint8_t* p, size_t count) noexcept {
    for (size_t i = 0; i < count; ++i) if (p[i]) return false;
    return true;
}
bool less_entry(const PointerIndexEntry& a, const PointerIndexEntry& b) noexcept {
    return a.value < b.value || (a.value == b.value && a.slot < b.slot);
}
bool valid_entry(const PointerIndexEntry& entry, uint32_t width) noexcept {
    const uint64_t max = width == 4 ? UINT32_MAX : UINT64_MAX;
    return entry.value <= max && entry.slot <= max - (width - 1);
}
void poll(const PointerIndexCancellation& cancel, PointerIndexPhase phase,
          const PointerIndexCounters& counters) {
    if (cancel.requested && cancel.requested(cancel.context, phase, counters))
        throw Failure{{PointerIndexOutcome::Cancelled, PointerIndexError::None, 0, false, "cancelled"}};
}
bool valid_ops(const PointerIndexFileOps& ops) noexcept {
    return (!ops.context || ops.owner) && ops.open && ops.size && ops.read && ops.write && ops.resize && ops.flush &&
           ops.close && ops.remove && ops.replace;
}
bool valid_path(const std::wstring& path, size_t max) noexcept {
    if (path.empty() || path.size() > max || path.find(L'\0') != std::wstring::npos) return false;
    const auto slash = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    const bool drive = path.size() >= 3 && ((path[0] >= L'A' && path[0] <= L'Z') ||
        (path[0] >= L'a' && path[0] <= L'z')) && path[1] == L':' && slash(path[2]);
    const bool unc = path.size() >= 5 && slash(path[0]) && slash(path[1]);
    return (drive || unc) && !slash(path.back());
}
bool valid_utf8(const std::string& text) noexcept {
    if (text.empty()) return false;
    size_t i = 0;
    while (i < text.size()) {
        uint32_t c = static_cast<uint8_t>(text[i++]);
        if (!c) return false;
        if (c < 0x80) continue;
        unsigned n = 0;
        uint32_t min = 0;
        if (c >= 0xc2 && c <= 0xdf) { n = 1; c &= 0x1f; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { n = 2; c &= 0x0f; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { n = 3; c &= 7; min = 0x10000; }
        else return false;
        if (n > text.size() - i) return false;
        while (n--) {
            const uint32_t next = static_cast<uint8_t>(text[i++]);
            if ((next & 0xc0) != 0x80) return false;
            c = (c << 6) | (next & 0x3f);
        }
        if (c < min || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return false;
    }
    return true;
}
void check_budgets(const PointerIndexBudgets& b) {
    if (!b.chunk_entries || b.max_modules > 4096 || b.max_disk_bytes > kMaxFile ||
        b.max_entries > (kMaxFile - pointer_index_format::header_bytes) / 16 ||
        b.chunk_entries > SIZE_MAX / sizeof(PointerIndexEntry) ||
        b.max_metadata_bytes > static_cast<uint64_t>(SIZE_MAX) ||
        b.max_ram_bytes > static_cast<uint64_t>(SIZE_MAX))
        refuse(PointerIndexError::InvalidArgument, "invalid budgets");
}
uint64_t metadata_size(const PointerIndexSnapshot& s, const PointerIndexBudgets& b,
                       PointerIndexError invalid = PointerIndexError::InvalidArgument) {
    if (!s.pid || !s.session || !s.generation || (s.pointer_width != 4 && s.pointer_width != 8))
        refuse(invalid, "invalid immutable snapshot identity/width");
    if (s.modules.size() > b.max_modules) refuse(PointerIndexError::BudgetExceeded, "module count budget");
    uint64_t total = 0, roots = 0, end = 0;
    for (size_t i = 0; i < s.modules.size(); ++i) {
        const auto& m = s.modules[i];
        const uint64_t max = s.pointer_width == 4 ? UINT32_MAX : UINT64_MAX;
        if (!m.base || m.base > max || m.size < s.pointer_width || m.size > UINT64_MAX - m.base ||
            m.size - 1 > max - m.base || (i && m.base < end) || !m.build.checked ||
            m.build.machine != static_cast<uint32_t>(s.pointer_width == 4 ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_AMD64) ||
            m.build.image_size != m.size || zeros(m.build.hash.data(), m.build.hash.size()) ||
            !valid_utf8(m.name) || !valid_utf8(m.path))
            refuse(invalid, "unchecked/invalid/overlapping module identity");
        end = m.base + m.size;
        for (size_t j = 0; j < i; ++j)
            if (s.modules[j].path == m.path) refuse(invalid, "ambiguous duplicate module path");
        if (m.name.size() > UINT32_MAX || m.path.size() > UINT32_MAX || m.root_rvas.size() > UINT32_MAX)
            refuse(PointerIndexError::BudgetExceeded, "module record count/size overflow");
        roots = sum(roots, m.root_rvas.size());
        if (roots > b.max_roots) refuse(PointerIndexError::BudgetExceeded, "root count budget");
        for (size_t j = 0; j < m.root_rvas.size(); ++j)
            if (m.root_rvas[j] > m.size - s.pointer_width ||
                (j && m.root_rvas[j - 1] >= m.root_rvas[j]))
                refuse(invalid, "invalid/duplicate/unsorted module-relative root RVA");
        const uint64_t bytes = sum(sum(kModuleHeader, m.name.size()),
                                   sum(m.path.size(), product(m.root_rvas.size(), 8)));
        if (bytes > UINT32_MAX) refuse(PointerIndexError::BudgetExceeded, "module record bytes overflow");
        total = sum(total, bytes);
        if (total > b.max_metadata_bytes) refuse(PointerIndexError::BudgetExceeded, "metadata byte budget");
    }
    return total;
}
std::vector<uint8_t> serialize_metadata(const PointerIndexSnapshot& snapshot, size_t bytes) {
    std::vector<uint8_t> data(bytes);
    size_t offset = 0;
    for (const auto& m : snapshot.modules) {
        const size_t count = kModuleHeader + m.name.size() + m.path.size() + m.root_rvas.size() * 8;
        uint8_t* p = data.data() + offset;
        put32(p, static_cast<uint32_t>(count));
        put32(p + 4, static_cast<uint32_t>(m.name.size()));
        put32(p + 8, static_cast<uint32_t>(m.path.size()));
        put32(p + 12, static_cast<uint32_t>(m.root_rvas.size()));
        put64(p + 16, m.base); put64(p + 24, m.size);
        put32(p + 32, m.build.machine); put32(p + 36, m.build.timestamp);
        put32(p + 40, m.build.checksum); put32(p + 44, 1);
        put64(p + 48, m.build.image_size);
        std::memcpy(p + 56, m.build.hash.data(), 32);
        size_t cursor = kModuleHeader;
        std::memcpy(p + cursor, m.name.data(), m.name.size()); cursor += m.name.size();
        std::memcpy(p + cursor, m.path.data(), m.path.size()); cursor += m.path.size();
        for (uint64_t rva : m.root_rvas) { put64(p + cursor, rva); cursor += 8; }
        offset += count;
    }
    return data;
}

bool native_open(void*, const wchar_t* path, PointerIndexOpenMode mode, void*& handle, uint32_t& e) noexcept {
    const bool create = mode == PointerIndexOpenMode::CreateExclusive;
    HANDLE h = CreateFileW(path, create ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ,
        mode == PointerIndexOpenMode::ReadImmutable ? FILE_SHARE_READ : 0, nullptr,
        create ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) { e = GetLastError(); handle = nullptr; return false; }
    handle = h;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) { e = GetLastError(); return false; }
    if (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        e = ERROR_INVALID_DATA; return false;
    }
    e = 0; return true;
}
bool native_size(void*, void* h, uint64_t& size, uint32_t& e) noexcept {
    LARGE_INTEGER value{};
    if (!GetFileSizeEx(h, &value)) { e = GetLastError(); return false; }
    if (value.QuadPart < 0) { e = ERROR_INVALID_DATA; return false; }
    size = static_cast<uint64_t>(value.QuadPart); e = 0; return true;
}
bool seek_file(void* h, uint64_t offset, uint32_t& e) noexcept {
    if (offset > kMaxFile) { e = ERROR_ARITHMETIC_OVERFLOW; return false; }
    LARGE_INTEGER value{}; value.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, value, nullptr, FILE_BEGIN)) { e = GetLastError(); return false; }
    return true;
}
bool native_read(void*, void* h, uint64_t offset, void* data, uint32_t bytes,
                 uint32_t& transferred, uint32_t& e) noexcept {
    transferred = 0;
    if (!seek_file(h, offset, e)) return false;
    DWORD n = 0;
    const BOOL ok = ReadFile(h, data, bytes, &n, nullptr);
    transferred = n; e = ok ? 0 : GetLastError(); return ok != FALSE;
}
bool native_write(void*, void* h, uint64_t offset, const void* data, uint32_t bytes,
                  uint32_t& transferred, uint32_t& e) noexcept {
    transferred = 0;
    if (!seek_file(h, offset, e)) return false;
    DWORD n = 0;
    const BOOL ok = WriteFile(h, data, bytes, &n, nullptr);
    transferred = n; e = ok ? 0 : GetLastError(); return ok != FALSE;
}
bool native_resize(void*, void* h, uint64_t size, uint32_t& e) noexcept {
    if (!seek_file(h, size, e)) return false;
    if (!SetEndOfFile(h)) { e = GetLastError(); return false; }
    e = 0; return true;
}
bool native_flush(void*, void* h, uint32_t& e) noexcept {
    if (!FlushFileBuffers(h)) { e = GetLastError(); return false; }
    e = 0; return true;
}
bool native_close(void*, void* h, uint32_t& e) noexcept {
    if (!CloseHandle(h)) { e = GetLastError(); return false; }
    e = 0; return true;
}
bool native_remove(void*, const wchar_t* path, uint32_t& e) noexcept {
    if (DeleteFileW(path)) { e = 0; return true; }
    e = GetLastError();
    if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) { e = 0; return true; }
    return false;
}
bool native_replace(void*, const wchar_t* staged, const wchar_t* final, uint32_t& e) noexcept {
    if (!MoveFileExW(staged, final, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        e = GetLastError(); return false;
    }
    e = 0; return true;
}

} // namespace

namespace pointer_index_detail {
struct Owner {
    struct File {
        std::wstring path;
        void* handle = nullptr;
        bool owned_path = false;
        uint64_t bytes = 0;
    };
    PointerIndexFileOps ops;
    PointerIndexBudgets budgets;
    PointerIndexRecoveryInfo info;
    PointerIndexCounters counters;
    std::array<File, 4> files; // Work A, Work B, stage, journal (deleted last).
    Owner* next = nullptr;
};
struct Access {
    static void give(PointerIndexRecovery& recovery, Owner* owner) noexcept { recovery.owner_ = owner; }
    static void give(PointerIndex& index, std::unique_ptr<PointerIndex::Impl> impl) noexcept {
        index.impl_ = std::move(impl);
    }
    static std::unique_ptr<PointerIndex::Impl> make_impl();
    static size_t impl_bytes() noexcept;
};
} // namespace pointer_index_detail

namespace {
using pointer_index_detail::Owner;
std::mutex orphan_mutex;
Owner* orphans = nullptr;

bool pending(const Owner& owner) noexcept {
    for (const auto& f : owner.files) if (f.handle || f.owned_path) return true;
    return false;
}
bool close_file(Owner& owner, size_t index, uint32_t& e) noexcept {
    auto& f = owner.files[index];
    if (!f.handle) return true;
    if (!owner.ops.close(owner.ops.context, f.handle, e)) return false;
    f.handle = nullptr; --owner.counters.open_handles; return true;
}
bool remove_file(Owner& owner, size_t index, uint32_t& e) noexcept {
    auto& f = owner.files[index];
    if (!f.owned_path) return true;
    if (f.handle) { e = ERROR_SHARING_VIOLATION; return false; }
    if (!owner.ops.remove(owner.ops.context, f.path.c_str(), e)) return false;
    f.owned_path = false; --owner.counters.temporary_files;
    owner.counters.disk_bytes -= f.bytes; f.bytes = 0; return true;
}
PointerIndexStatus cleanup(Owner& owner) noexcept {
    uint32_t first = 0, e = 0;
    for (size_t i = 0; i < owner.files.size(); ++i)
        if (!close_file(owner, i, e) && !first) first = e ? e : ERROR_GEN_FAILURE;
    for (size_t i = 0; i < 3; ++i)
        if (!remove_file(owner, i, e) && !first) first = e ? e : ERROR_GEN_FAILURE;
    // Preserve the persistent ownership marker while any sibling still needs a
    // retry. Restart recovery can then discover every outstanding obligation.
    if (!owner.files[0].owned_path && !owner.files[1].owned_path && !owner.files[2].owned_path)
        if (!remove_file(owner, 3, e) && !first) first = e ? e : ERROR_GEN_FAILURE;
    if (!pending(owner)) { owner.counters.disk_bytes_exact = true; return complete(); }
    auto result = error(PointerIndexError::CleanupPending, "exact file/handle cleanup remains", first);
    result.cleanup_pending = true; return result;
}
void release_owner(Owner* owner) noexcept {
    if (!owner) return;
    if (cleanup(*owner)) { delete owner; return; }
    std::lock_guard lock(orphan_mutex);
    owner->next = orphans; orphans = owner;
}
void make_paths(Owner& owner, const PointerIndexRecoveryToken& token) {
    if (!token.transaction || !valid_path(token.final_path, 32000))
        refuse(PointerIndexError::InvalidArgument, "invalid unique transaction token/path");
    owner.info.token = token;
    std::wstring suffix = L".b1-";
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (int i = 15; i >= 0; --i) suffix.push_back(hex[(token.transaction >> (i * 4)) & 15]);
    constexpr const wchar_t* tails[] = {L".a", L".b", L".stage", L".pending"};
    for (size_t i = 0; i < 4; ++i) {
        auto& path = owner.files[i].path;
        path.reserve(token.final_path.size() + suffix.size() + std::char_traits<wchar_t>::length(tails[i]));
        path.assign(token.final_path).append(suffix).append(tails[i]);
    }
}
uint64_t owner_ram(const Owner& owner) {
    uint64_t bytes = sum(kRamAllowance, sizeof(Owner));
    bytes = sum(bytes, product(owner.info.token.final_path.capacity() + 1, sizeof(wchar_t)));
    for (const auto& f : owner.files) bytes = sum(bytes, product(f.path.capacity() + 1, sizeof(wchar_t)));
    return bytes;
}
void create_file(Owner& owner, size_t index, PointerIndexOpenMode mode) {
    auto& f = owner.files[index];
    uint32_t e = 0;
    void* h = nullptr;
    const bool ok = owner.ops.open(owner.ops.context, f.path.c_str(), mode, h, e);
    if (h) {
        f.handle = h;
        ++owner.counters.open_handles;
        owner.counters.peak_open_handles = (std::max)(owner.counters.peak_open_handles, owner.counters.open_handles);
        if (mode == PointerIndexOpenMode::CreateExclusive) {
            f.owned_path = true; ++owner.counters.temporary_files;
        }
    }
    if (!ok || !h) refuse(PointerIndexError::IoFailure, "file open/create failed", e);
}
void require_absent_siblings(Owner& owner) {
    // A preexisting sibling is not ours even when the caller accidentally reused
    // a token. Refuse before creating the journal, never turn it into recovery
    // ownership. The caller serializes operations on its unique transaction ID.
    for (size_t i = 0; i < 3; ++i) {
        uint32_t e = 0; void* handle = nullptr;
        const bool ok = owner.ops.open(owner.ops.context, owner.files[i].path.c_str(),
                                      PointerIndexOpenMode::RecoverExclusive, handle, e);
        if (handle) {
            owner.files[i].handle = handle; ++owner.counters.open_handles;
            owner.counters.peak_open_handles = (std::max)(owner.counters.peak_open_handles, owner.counters.open_handles);
        }
        if (ok || handle) refuse(PointerIndexError::InvalidArgument, "preexisting transaction sibling is not owned");
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND)
            refuse(PointerIndexError::IoFailure, "cannot prove transaction sibling absent", e);
    }
}
uint64_t file_size(Owner& owner, size_t index) {
    uint64_t size = 0; uint32_t e = 0;
    if (!owner.ops.size(owner.ops.context, owner.files[index].handle, size, e))
        refuse(PointerIndexError::IoFailure, "file size failed", e);
    if (size > kMaxFile) refuse(PointerIndexError::CorruptHeader, "file extent exceeds signed offsets");
    return size;
}
void charge_extent(Owner& owner, size_t index, uint64_t extent) {
    auto& f = owner.files[index];
    if (extent > kMaxFile) refuse(PointerIndexError::BudgetExceeded, "file offset overflow");
    if (extent <= f.bytes) return;
    const uint64_t total = sum(owner.counters.disk_bytes, extent - f.bytes);
    if (total > owner.budgets.max_disk_bytes) refuse(PointerIndexError::BudgetExceeded, "disk extent budget");
    // Reserve the entire attempted extent. On short/error I/O the reservation
    // remains conservative until exact deletion, rather than undercounting debt.
    owner.counters.disk_bytes = total;
    owner.counters.peak_disk_bytes = (std::max)(total, owner.counters.peak_disk_bytes);
    f.bytes = extent;
}
void exact_write(Owner& owner, size_t index, uint64_t offset, const void* data, size_t bytes) {
    const auto* p = static_cast<const uint8_t*>(data);
    while (bytes) {
        const uint32_t n = static_cast<uint32_t>((std::min)(bytes, kIoBytes));
        charge_extent(owner, index, sum(offset, n));
        uint32_t actual = 0, e = 0;
        const bool ok = owner.ops.write(owner.ops.context, owner.files[index].handle, offset, p, n, actual, e);
        add_counter(owner.counters.bytes_written, (std::min)(actual, n));
        if (!ok || actual != n) owner.counters.disk_bytes_exact = false;
        if (actual > n) refuse(PointerIndexError::ShortIo, "write reported an impossible transfer", e);
        if (!ok) refuse(PointerIndexError::IoFailure, "write failed", e);
        if (actual != n) refuse(PointerIndexError::ShortIo, "short write", e);
        offset += n; p += n; bytes -= n;
    }
}
void exact_read(Owner& owner, size_t index, uint64_t offset, void* data, size_t bytes,
                const PointerIndexCancellation& cancel, PointerIndexPhase phase) {
    auto* p = static_cast<uint8_t*>(data);
    while (bytes) {
        poll(cancel, phase, owner.counters);
        const uint32_t n = static_cast<uint32_t>((std::min)(bytes, kIoBytes));
        if (sum(offset, n, PointerIndexError::CorruptHeader) > kMaxFile)
            refuse(PointerIndexError::CorruptHeader, "read offset overflow");
        uint32_t actual = 0, e = 0;
        const bool ok = owner.ops.read(owner.ops.context, owner.files[index].handle, offset, p, n, actual, e);
        add_counter(owner.counters.bytes_read, (std::min)(actual, n));
        if (actual > n) refuse(PointerIndexError::ShortIo, "read reported an impossible transfer", e);
        if (!ok) refuse(PointerIndexError::IoFailure, "read failed", e);
        if (actual != n) refuse(PointerIndexError::ShortIo, "short read", e);
        offset += n; p += n; bytes -= n;
    }
}
void flush_file(Owner& owner, size_t index) {
    uint32_t e = 0;
    if (!owner.ops.flush(owner.ops.context, owner.files[index].handle, e))
        refuse(PointerIndexError::IoFailure, "flush failed", e);
}
void close_checked(Owner& owner, size_t index) {
    uint32_t e = 0;
    if (!close_file(owner, index, e)) refuse(PointerIndexError::IoFailure, "close failed; handle retained", e);
}
void remove_checked(Owner& owner, size_t index) {
    uint32_t e = 0;
    if (!remove_file(owner, index, e)) refuse(PointerIndexError::CleanupPending, "temporary deletion failed", e);
}
void truncate_work(Owner& owner, size_t index) {
    uint32_t e = 0;
    if (!owner.ops.resize(owner.ops.context, owner.files[index].handle, kWorkHeader, e)) {
        owner.counters.disk_bytes_exact = false;
        refuse(PointerIndexError::IoFailure, "work truncation failed", e);
    }
    if (file_size(owner, index) != kWorkHeader) {
        owner.counters.disk_bytes_exact = false;
        refuse(PointerIndexError::ShortIo, "work truncation not exact");
    }
    auto& f = owner.files[index];
    owner.counters.disk_bytes -= f.bytes - kWorkHeader; f.bytes = kWorkHeader;
}
void write_marker(Owner& owner, PointerIndexPhase phase) {
    owner.info.phase = phase;
    std::array<uint8_t, kMarkerBytes> b{};
    std::memcpy(b.data(), kMarkerMagic.data(), 8);
    put32(b.data() + 8, 1); put32(b.data() + 12, kMarkerBytes);
    put64(b.data() + 16, owner.info.token.transaction);
    put64(b.data() + 24, hash_bytes(kHashSeed, owner.info.token.final_path.data(),
                                  owner.info.token.final_path.size() * sizeof(wchar_t)));
    put32(b.data() + 32, static_cast<uint32_t>(phase)); put32(b.data() + 36, owner.info.pid);
    put64(b.data() + 40, owner.info.session); put64(b.data() + 48, owner.info.generation);
    put64(b.data() + 56, owner.counters.collected_entries);
    put64(b.data() + 64, owner.counters.stored_entries);
    put64(b.data() + 72, owner.counters.disk_bytes);
    put64(b.data() + 80, hash_bytes(kHashSeed, b.data(), b.size()));
    owner.info.marker_valid = false;
    exact_write(owner, 3, 0, b.data(), b.size());
    flush_file(owner, 3); owner.info.marker_valid = true;
}

struct Header {
    uint32_t state = 2, width = 0, modules = 0, pid = 0;
    uint64_t session = 0, generation = 0, transaction = 0, metadata = 0;
    uint64_t count = 0, offset = 0, bytes = 0, metadata_hash = kHashSeed, entries_hash = kHashSeed, roots = 0;
};
std::array<uint8_t, pointer_index_format::header_bytes> encode_header(const Header& h) noexcept {
    std::array<uint8_t, pointer_index_format::header_bytes> b{};
    std::memcpy(b.data(), kMagic.data(), 8);
    put32(b.data() + 8, pointer_index_format::version); put32(b.data() + 12, static_cast<uint32_t>(b.size()));
    put32(b.data() + 16, h.state); put32(b.data() + 20, pointer_index_format::entry_bytes);
    put32(b.data() + 24, h.width); put32(b.data() + 28, h.modules); put32(b.data() + 32, h.pid);
    put64(b.data() + 40, h.session); put64(b.data() + 48, h.generation);
    put64(b.data() + 56, h.transaction); put64(b.data() + 64, h.metadata);
    put64(b.data() + 72, h.count); put64(b.data() + 80, h.offset); put64(b.data() + 88, h.bytes);
    put64(b.data() + 96, h.metadata_hash); put64(b.data() + 104, h.entries_hash);
    put64(b.data() + 120, h.roots);
    put64(b.data() + 112, hash_bytes(kHashSeed, b.data(), b.size()));
    return b;
}
Header decode_header(std::array<uint8_t, pointer_index_format::header_bytes> b,
                     const PointerIndexBudgets& budgets, uint64_t file_bytes) {
    if (std::memcmp(b.data(), kMagic.data(), 8) || get32(b.data() + 8) != pointer_index_format::version ||
        get32(b.data() + 12) != b.size() || get32(b.data() + 16) != 2 ||
        get32(b.data() + 20) != pointer_index_format::entry_bytes || !zeros(b.data() + 36, 4) ||
        !zeros(b.data() + 128, 32)) refuse(PointerIndexError::CorruptHeader, "unsupported/incomplete index header");
    const uint64_t checksum = get64(b.data() + 112); put64(b.data() + 112, 0);
    if (hash_bytes(kHashSeed, b.data(), b.size()) != checksum)
        refuse(PointerIndexError::ChecksumMismatch, "header checksum mismatch");
    Header h;
    h.width = get32(b.data() + 24); h.modules = get32(b.data() + 28); h.pid = get32(b.data() + 32);
    h.session = get64(b.data() + 40); h.generation = get64(b.data() + 48);
    h.transaction = get64(b.data() + 56); h.metadata = get64(b.data() + 64);
    h.count = get64(b.data() + 72); h.offset = get64(b.data() + 80); h.bytes = get64(b.data() + 88);
    h.metadata_hash = get64(b.data() + 96); h.entries_hash = get64(b.data() + 104); h.roots = get64(b.data() + 120);
    if (!h.pid || !h.session || !h.generation || !h.transaction || (h.width != 4 && h.width != 8))
        refuse(PointerIndexError::CorruptHeader, "invalid snapshot identity/width");
    const uint64_t offset = sum(b.size(), h.metadata, PointerIndexError::CorruptHeader);
    const uint64_t extent = sum(offset, product(h.count, 16, PointerIndexError::CorruptHeader), PointerIndexError::CorruptHeader);
    if (h.offset != offset || h.bytes != extent || extent > kMaxFile || file_bytes != extent ||
        product(h.modules, kModuleHeader, PointerIndexError::CorruptHeader) > h.metadata ||
        product(h.roots, 8, PointerIndexError::CorruptHeader) > h.metadata)
        refuse(PointerIndexError::CorruptHeader, "invalid counts/offsets/exact file extent");
    if (h.count > budgets.max_entries || h.metadata > budgets.max_metadata_bytes ||
        h.modules > budgets.max_modules || h.roots > budgets.max_roots || h.bytes > budgets.max_disk_bytes)
        refuse(PointerIndexError::BudgetExceeded, "index exceeds open budgets");
    return h;
}
PointerIndexSnapshot parse_metadata(const Header& h, const std::vector<uint8_t>& bytes,
                                    const PointerIndexBudgets& budgets, uint64_t& ram) {
    PointerIndexSnapshot s;
    s.pid = h.pid; s.session = h.session; s.generation = h.generation; s.pointer_width = h.width;
    ram = sum(ram, product(h.modules, sizeof(PointerIndexModule)));
    if (ram > budgets.max_ram_bytes) refuse(PointerIndexError::BudgetExceeded, "module object RAM budget");
    s.modules.reserve(h.modules);
    size_t offset = 0; uint64_t roots = 0;
    for (uint32_t i = 0; i < h.modules; ++i) {
        if (bytes.size() - offset < kModuleHeader) refuse(PointerIndexError::CorruptMetadata, "truncated module record");
        const uint8_t* p = bytes.data() + offset;
        const uint32_t record = get32(p), name = get32(p + 4), path = get32(p + 8), count = get32(p + 12);
        const uint64_t expected = sum(sum(kModuleHeader, name, PointerIndexError::CorruptMetadata),
            sum(path, product(count, 8, PointerIndexError::CorruptMetadata), PointerIndexError::CorruptMetadata),
            PointerIndexError::CorruptMetadata);
        roots = sum(roots, count, PointerIndexError::CorruptMetadata);
        if (record != expected || record > bytes.size() - offset || !name || !path ||
            roots > h.roots || get32(p + 44) != 1 || !zeros(p + 88, 8))
            refuse(PointerIndexError::CorruptMetadata, "invalid module record length/count/flags");
        ram = sum(ram, sum(sum(name, path), sum(2, product(count, 8))));
        if (ram > budgets.max_ram_bytes) refuse(PointerIndexError::BudgetExceeded, "module strings/roots RAM budget");
        PointerIndexModule m;
        m.base = get64(p + 16); m.size = get64(p + 24); m.build.checked = true;
        m.build.machine = get32(p + 32); m.build.timestamp = get32(p + 36);
        m.build.checksum = get32(p + 40); m.build.image_size = get64(p + 48);
        std::memcpy(m.build.hash.data(), p + 56, 32);
        m.name.assign(reinterpret_cast<const char*>(p + kModuleHeader), name);
        m.path.assign(reinterpret_cast<const char*>(p + kModuleHeader + name), path);
        m.root_rvas.resize(count);
        const uint8_t* r = p + kModuleHeader + name + path;
        for (uint32_t j = 0; j < count; ++j) m.root_rvas[j] = get64(r + static_cast<size_t>(j) * 8);
        // Account actual STL capacities, including small-string storage already
        // covered conservatively by the per-module object charge.
        const uint64_t requested = static_cast<uint64_t>(name) + path + 2 + static_cast<uint64_t>(count) * 8;
        const uint64_t capacities = m.name.capacity() + m.path.capacity() + 2 + m.root_rvas.capacity() * 8;
        if (capacities > requested) ram = sum(ram, capacities - requested);
        if (ram > budgets.max_ram_bytes) refuse(PointerIndexError::BudgetExceeded, "module capacity RAM budget");
        s.modules.push_back(std::move(m)); offset += record;
    }
    if (offset != bytes.size() || roots != h.roots) refuse(PointerIndexError::CorruptMetadata, "metadata trailing bytes/root count");
    if (metadata_size(s, budgets, PointerIndexError::CorruptMetadata) != h.metadata)
        refuse(PointerIndexError::CorruptMetadata, "noncanonical metadata bytes");
    return s;
}
struct Work {
    uint64_t count = 0, run = 0, hash = kHashSeed, fingerprint = 0;
};
void write_work_header(Owner& owner, size_t file, const Work& work, uint32_t width, bool done) {
    std::array<uint8_t, kWorkHeader> b{};
    std::memcpy(b.data(), kWorkMagic.data(), 8); put32(b.data() + 8, 1); put32(b.data() + 12, static_cast<uint32_t>(b.size()));
    put64(b.data() + 16, owner.info.token.transaction); put64(b.data() + 24, work.count);
    put64(b.data() + 32, work.run); put32(b.data() + 40, width); put32(b.data() + 44, done ? 2 : 1);
    put64(b.data() + 48, work.hash); put64(b.data() + 64, work.fingerprint);
    put64(b.data() + 56, hash_bytes(kHashSeed, b.data(), b.size()));
    exact_write(owner, file, 0, b.data(), b.size());
}
void validate_work(Owner& owner, size_t file, const Work& work, uint32_t width,
                   std::span<PointerIndexEntry> buffer, const PointerIndexCancellation& cancel) {
    std::array<uint8_t, kWorkHeader> b{};
    exact_read(owner, file, 0, b.data(), b.size(), cancel, PointerIndexPhase::Merge);
    const uint64_t checksum = get64(b.data() + 56); put64(b.data() + 56, 0);
    if (std::memcmp(b.data(), kWorkMagic.data(), 8) || get32(b.data() + 8) != 1 ||
        get32(b.data() + 12) != b.size() || get64(b.data() + 16) != owner.info.token.transaction ||
        get64(b.data() + 24) != work.count || get64(b.data() + 32) != work.run ||
        get32(b.data() + 40) != width || get32(b.data() + 44) != 2 || get64(b.data() + 48) != work.hash ||
        get64(b.data() + 64) != work.fingerprint || !zeros(b.data() + 72, 24) ||
        hash_bytes(kHashSeed, b.data(), b.size()) != checksum ||
        file_size(owner, file) != sum(kWorkHeader, product(work.count, 16)))
        refuse(PointerIndexError::ChecksumMismatch, "work header/extent mismatch");
    uint64_t hash = kHashSeed, fingerprint = 0;
    for (uint64_t i = 0; i < work.count;) {
        const size_t n = static_cast<size_t>((std::min)(work.count - i, static_cast<uint64_t>(buffer.size())));
        exact_read(owner, file, kWorkHeader + i * 16, buffer.data(), n * 16, cancel, PointerIndexPhase::Merge);
        hash = hash_bytes(hash, buffer.data(), n * 16);
        fingerprint = fingerprint_entries(fingerprint, buffer.data(), n, i); i += n;
    }
    if (hash != work.hash || fingerprint != work.fingerprint)
        refuse(PointerIndexError::ChecksumMismatch, "work payload checksum mismatch");
}
// In-place heapsort permits cancellation DURING sort without a throwing
// comparator or an unbounded auxiliary allocation.
void sort_chunk(std::span<PointerIndexEntry> entries, Owner& owner, const PointerIndexCancellation& cancel) {
    poll(cancel, PointerIndexPhase::Sort, owner.counters);
    const auto sift = [&](size_t root, size_t count) {
        while (root < count / 2) {
            size_t child = root * 2 + 1;
            add_counter(owner.counters.comparisons, 1);
            if (child + 1 < count && less_entry(entries[child], entries[child + 1])) ++child;
            add_counter(owner.counters.comparisons, 1);
            if (!less_entry(entries[root], entries[child])) break;
            std::swap(entries[root], entries[child]); root = child;
            if (!(owner.counters.comparisons & 255)) poll(cancel, PointerIndexPhase::Sort, owner.counters);
        }
    };
    for (size_t i = entries.size() / 2; i; --i) {
        sift(i - 1, entries.size());
        if (!(i & 127)) poll(cancel, PointerIndexPhase::Sort, owner.counters);
    }
    for (size_t n = entries.size(); n > 1; --n) {
        std::swap(entries[0], entries[n - 1]); sift(0, n - 1);
        if (!(n & 127)) poll(cancel, PointerIndexPhase::Sort, owner.counters);
    }
    poll(cancel, PointerIndexPhase::Sort, owner.counters);
}
Work merge_pass(Owner& owner, size_t input, size_t output, const Work& work,
                std::span<PointerIndexEntry> memory, uint32_t width, const PointerIndexCancellation& cancel) {
    const size_t capacity = (std::min)(memory.size() / 3, kIoBytes / 16);
    const auto left_buffer = memory.first(capacity);
    const auto right_buffer = memory.subspan(capacity, capacity);
    const auto out_buffer = memory.subspan(capacity * 2, capacity);
    struct Cursor { uint64_t disk = 0, end = 0; size_t pos = 0, count = 0; };
    Work next{work.count, work.run > work.count - work.run ? work.count : work.run * 2, kHashSeed};
    truncate_work(owner, output);
    write_work_header(owner, output, next, width, false);
    uint64_t written = 0, source_fingerprint = 0;
    size_t used = 0;
    const auto flush = [&] {
        if (!used) return;
        poll(cancel, PointerIndexPhase::Merge, owner.counters);
        exact_write(owner, output, kWorkHeader + written * 16, out_buffer.data(), used * 16);
        next.hash = hash_bytes(next.hash, out_buffer.data(), used * 16);
        next.fingerprint = fingerprint_entries(next.fingerprint, out_buffer.data(), used, written);
        written += used; used = 0;
    };
    const auto fill = [&](Cursor& c, std::span<PointerIndexEntry> buffer) {
        if (c.pos < c.count || c.disk == c.end) return;
        c.count = static_cast<size_t>((std::min)(c.end - c.disk, static_cast<uint64_t>(capacity)));
        c.pos = 0;
        exact_read(owner, input, kWorkHeader + c.disk * 16, buffer.data(), c.count * 16, cancel, PointerIndexPhase::Merge);
        source_fingerprint = fingerprint_entries(source_fingerprint, buffer.data(), c.count, c.disk);
        c.disk += c.count;
    };
    for (uint64_t base = 0; base < work.count;) {
        const uint64_t middle = base + (std::min)(work.run, work.count - base);
        const uint64_t end = middle + (std::min)(work.run, work.count - middle);
        Cursor left{base, middle}, right{middle, end};
        while (left.disk < left.end || left.pos < left.count || right.disk < right.end || right.pos < right.count) {
            fill(left, left_buffer); fill(right, right_buffer);
            const bool have_left = left.pos < left.count, have_right = right.pos < right.count;
            add_counter(owner.counters.comparisons, have_left && have_right ? 1 : 0);
            if (have_left && (!have_right || !less_entry(right_buffer[right.pos], left_buffer[left.pos])))
                out_buffer[used++] = left_buffer[left.pos++];
            else out_buffer[used++] = right_buffer[right.pos++];
            if (used == capacity) flush();
        }
        base = end;
    }
    flush();
    if (written != work.count) refuse(PointerIndexError::CorruptEntries, "merge count mismatch");
    if (source_fingerprint != work.fingerprint) refuse(PointerIndexError::ChecksumMismatch, "source changed during actual merge reads");
    write_work_header(owner, output, next, width, true); flush_file(owner, output);
    ++owner.counters.merge_passes;
    validate_work(owner, output, next, width, memory, cancel);
    return next;
}
void validate_entries(Owner& owner, size_t file, const Header& h,
                      std::span<PointerIndexEntry> buffer, const PointerIndexCancellation& cancel) {
    uint64_t hash = kHashSeed; PointerIndexEntry previous{}; bool have_previous = false;
    for (uint64_t i = 0; i < h.count;) {
        const size_t n = static_cast<size_t>((std::min)(h.count - i, static_cast<uint64_t>(buffer.size())));
        exact_read(owner, file, h.offset + i * 16, buffer.data(), n * 16, cancel, PointerIndexPhase::Validate);
        hash = hash_bytes(hash, buffer.data(), n * 16);
        for (size_t j = 0; j < n; ++j) {
            if (!valid_entry(buffer[j], h.width) || (have_previous && !less_entry(previous, buffer[j])))
                refuse(PointerIndexError::CorruptEntries, "invalid/duplicate/unsorted entries");
            previous = buffer[j]; have_previous = true;
            if (!(j & 255)) poll(cancel, PointerIndexPhase::Validate, owner.counters);
        }
        i += n;
    }
    if (hash != h.entries_hash) refuse(PointerIndexError::ChecksumMismatch, "entry checksum mismatch");
}
void finish_result(PointerIndexBuildResult& result, Owner*& owner) noexcept {
    if (!owner) return;
    result.phase = owner->info.phase;
    result.publication_uncertain = owner->info.publication_may_have_completed && !result.published;
    const PointerIndexStatus cleaned = cleanup(*owner);
    result.counters = owner->counters;
    if (!cleaned) {
        if (result.status.outcome == PointerIndexOutcome::Complete) result.status = cleaned;
        result.status.cleanup_pending = true;
        pointer_index_detail::Access::give(result.recovery, owner);
    } else delete owner;
    owner = nullptr;
}

} // namespace

PointerIndexFileOps PointerIndexFileOps::win32() noexcept {
    PointerIndexFileOps ops;
    ops.open = native_open; ops.size = native_size; ops.read = native_read; ops.write = native_write;
    ops.resize = native_resize; ops.flush = native_flush; ops.close = native_close;
    ops.remove = native_remove; ops.replace = native_replace;
    return ops;
}
PointerIndexRecovery::PointerIndexRecovery() noexcept = default;
PointerIndexRecovery::~PointerIndexRecovery() { release_owner(owner_); }
PointerIndexRecovery::PointerIndexRecovery(PointerIndexRecovery&& other) noexcept : owner_(std::exchange(other.owner_, nullptr)) {}
PointerIndexRecovery& PointerIndexRecovery::operator=(PointerIndexRecovery&& other) noexcept {
    if (this != &other) { release_owner(owner_); owner_ = std::exchange(other.owner_, nullptr); }
    return *this;
}
bool PointerIndexRecovery::pending() const noexcept { return owner_ && hx::pending(*owner_); }
const PointerIndexRecoveryInfo* PointerIndexRecovery::info() const noexcept { return owner_ ? &owner_->info : nullptr; }
PointerIndexCounters PointerIndexRecovery::counters() const noexcept { return owner_ ? owner_->counters : PointerIndexCounters{}; }
PointerIndexStatus PointerIndexRecovery::retry() noexcept {
    if (!owner_) return complete();
    auto status = cleanup(*owner_);
    if (status) { delete owner_; owner_ = nullptr; }
    return status;
}
PointerIndexStatus retry_pointer_index_orphans(PointerIndexCounters& remaining) noexcept {
    std::lock_guard lock(orphan_mutex);
    PointerIndexStatus status = complete(); remaining = {};
    Owner** link = &orphans;
    while (*link) {
        Owner* owner = *link;
        const auto attempt = cleanup(*owner);
        if (attempt) { *link = owner->next; delete owner; continue; }
        status = attempt;
        add_counter(remaining.disk_bytes, owner->counters.disk_bytes);
        remaining.open_handles += (std::min)(UINT32_MAX - remaining.open_handles, owner->counters.open_handles);
        remaining.temporary_files += (std::min)(UINT32_MAX - remaining.temporary_files, owner->counters.temporary_files);
        remaining.disk_bytes_exact = remaining.disk_bytes_exact && owner->counters.disk_bytes_exact;
        link = &owner->next;
    }
    return status;
}

PointerIndexBuildResult build_pointer_index(const PointerIndexRecoveryToken& token,
    const PointerIndexSnapshot& snapshot, const PointerIndexProducer& producer,
    const PointerIndexBudgets& budgets, const PointerIndexCancellation& cancel,
    const PointerIndexFileOps& ops) noexcept {
    PointerIndexBuildResult result;
    Owner* owner = nullptr;
    try {
        if (!valid_ops(ops) || !producer.next) refuse(PointerIndexError::InvalidArgument, "invalid file ops/producer");
        check_budgets(budgets);
        const uint64_t metadata_bytes = metadata_size(snapshot, budgets);
        if (sum(sum(pointer_index_format::header_bytes, metadata_bytes), product(budgets.max_entries, 16)) > kMaxFile)
            refuse(PointerIndexError::InvalidArgument, "entry budget plus metadata exceeds signed file offsets");
        if (!token.transaction || !valid_path(token.final_path, 32000))
            refuse(PointerIndexError::InvalidArgument, "invalid absolute transaction path/token");
        const uint64_t path_allowance = product(sum(token.final_path.size(), 40), 5 * sizeof(wchar_t));
        if (sum(sum(sum(kRamAllowance, sizeof(Owner)), path_allowance), sum(metadata_bytes, 48)) > budgets.max_ram_bytes)
            refuse(PointerIndexError::BudgetExceeded, "path/owner/metadata RAM budget");
        owner = new Owner;
        owner->ops = ops; owner->budgets = budgets; make_paths(*owner, token);
        owner->info.pid = snapshot.pid; owner->info.session = snapshot.session; owner->info.generation = snapshot.generation;
        const uint64_t fixed_ram = sum(owner_ram(*owner), metadata_bytes);
        if (fixed_ram > budgets.max_ram_bytes || budgets.max_ram_bytes - fixed_ram < 3 * sizeof(PointerIndexEntry))
            refuse(PointerIndexError::BudgetExceeded, "RAM budget cannot hold metadata and merge buffer");
        const uint64_t capacity = (std::min)((std::min)(budgets.chunk_entries, (std::max)(3ull, budgets.max_entries)),
            (budgets.max_ram_bytes - fixed_ram) / sizeof(PointerIndexEntry));
        if (capacity < 3 || capacity > SIZE_MAX / sizeof(PointerIndexEntry))
            refuse(PointerIndexError::InvalidArgument, "chunk must hold at least three entries");
        auto metadata = serialize_metadata(snapshot, static_cast<size_t>(metadata_bytes));
        Header h;
        h.state = 1; h.width = snapshot.pointer_width; h.modules = static_cast<uint32_t>(snapshot.modules.size());
        h.pid = snapshot.pid; h.session = snapshot.session; h.generation = snapshot.generation; h.transaction = token.transaction;
        h.metadata = metadata.size(); h.offset = sum(pointer_index_format::header_bytes, h.metadata); h.bytes = h.offset;
        h.metadata_hash = hash_bytes(kHashSeed, metadata.data(), metadata.size());
        for (const auto& module : snapshot.modules) h.roots += module.root_rvas.size();
        std::vector<PointerIndexEntry> buffer(static_cast<size_t>(capacity));
        owner->counters.peak_ram_bytes = sum(sum(owner_ram(*owner), metadata.capacity()), product(buffer.capacity(), 16));
        if (owner->counters.peak_ram_bytes > budgets.max_ram_bytes) refuse(PointerIndexError::BudgetExceeded, "buffer capacity RAM budget");
        poll(cancel, PointerIndexPhase::Collect, owner->counters);
        require_absent_siblings(*owner);
        create_file(*owner, 3, PointerIndexOpenMode::CreateExclusive); write_marker(*owner, PointerIndexPhase::Collect);
        create_file(*owner, 0, PointerIndexOpenMode::CreateExclusive);
        Work work{0, capacity, kHashSeed};
        write_work_header(*owner, 0, work, h.width, false);
        size_t filled = 0;
        bool ended = false;
        while (!ended) {
            poll(cancel, PointerIndexPhase::Collect, owner->counters);
            const uint64_t room = budgets.max_entries - owner->counters.collected_entries;
            // An empty-span probe can establish End at the exact cap without
            // accepting even one extra entry. More means no partial publication.
            const size_t offer = static_cast<size_t>((std::min)(room, static_cast<uint64_t>(buffer.size() - filled)));
            std::span<PointerIndexEntry> destination = std::span(buffer).subspan(filled, offer);
            size_t produced = 0;
            const auto state = producer.next(producer.context, destination, produced);
            if (produced > destination.size()) refuse(PointerIndexError::ProducerFailure, "producer reported count beyond offered span");
            if (state == PointerIndexProduce::Cancelled)
                throw Failure{{PointerIndexOutcome::Cancelled, PointerIndexError::None, 0, false, "producer cancelled"}};
            if (!offer && state == PointerIndexProduce::More)
                throw Failure{{PointerIndexOutcome::Truncated, PointerIndexError::BudgetExceeded, 0, false, "input entry budget; no partial publication"}};
            if (state == PointerIndexProduce::Error || (state == PointerIndexProduce::More && !produced) ||
                (state != PointerIndexProduce::More && state != PointerIndexProduce::End))
                refuse(PointerIndexError::ProducerFailure, "producer failed/stalled/invalid state");
            for (size_t i = 0; i < produced; ++i) {
                if (!valid_entry(destination[i], h.width)) refuse(PointerIndexError::InvalidEntry, "entry width/slot span overflow");
                if (!(i & 255)) poll(cancel, PointerIndexPhase::Collect, owner->counters);
            }
            filled += produced; owner->counters.collected_entries += produced;
            ended = state == PointerIndexProduce::End;
            if (filled == buffer.size() || (ended && filled)) {
                sort_chunk(std::span(buffer).first(filled), *owner, cancel);
                exact_write(*owner, 0, kWorkHeader + work.count * 16, buffer.data(), filled * 16);
                work.hash = hash_bytes(work.hash, buffer.data(), filled * 16);
                work.fingerprint = fingerprint_entries(work.fingerprint, buffer.data(), filled, work.count);
                work.count += filled; filled = 0; ++owner->counters.sorted_runs;
            }
        }
        write_work_header(*owner, 0, work, h.width, true); flush_file(*owner, 0);
        write_marker(*owner, PointerIndexPhase::Merge);
        validate_work(*owner, 0, work, h.width, buffer, cancel);
        size_t input = 0, output = 1;
        if (work.count > work.run) {
            create_file(*owner, 1, PointerIndexOpenMode::CreateExclusive);
            write_work_header(*owner, 1, Work{}, h.width, false);
        }
        while (work.count > work.run) {
            work = merge_pass(*owner, input, output, work, buffer, h.width, cancel);
            std::swap(input, output);
        }
        close_checked(*owner, output); remove_checked(*owner, output);
        create_file(*owner, 2, PointerIndexOpenMode::CreateExclusive);
        auto encoded = encode_header(h);
        exact_write(*owner, 2, 0, encoded.data(), encoded.size());
        exact_write(*owner, 2, encoded.size(), metadata.data(), metadata.size());
        uint64_t source_hash = kHashSeed; PointerIndexEntry previous{}; bool have_previous = false;
        for (uint64_t i = 0; i < work.count;) {
            const size_t n = static_cast<size_t>((std::min)(work.count - i, static_cast<uint64_t>(buffer.size())));
            exact_read(*owner, input, kWorkHeader + i * 16, buffer.data(), n * 16, cancel, PointerIndexPhase::Merge);
            source_hash = hash_bytes(source_hash, buffer.data(), n * 16);
            size_t unique = 0;
            for (size_t j = 0; j < n; ++j) {
                const PointerIndexEntry entry = buffer[j];
                if (!valid_entry(entry, h.width) || (have_previous && less_entry(entry, previous)))
                    refuse(PointerIndexError::CorruptEntries, "source invalid/out of order");
                if (!have_previous || entry != previous) buffer[unique++] = entry;
                else ++owner->counters.duplicate_entries;
                previous = entry; have_previous = true;
                if (!(j & 255)) poll(cancel, PointerIndexPhase::Merge, owner->counters);
            }
            poll(cancel, PointerIndexPhase::Merge, owner->counters);
            exact_write(*owner, 2, h.offset + h.count * 16, buffer.data(), unique * 16);
            h.entries_hash = hash_bytes(h.entries_hash, buffer.data(), unique * 16);
            h.count += unique; i += n;
        }
        if (source_hash != work.hash) refuse(PointerIndexError::ChecksumMismatch, "source changed during staged copy");
        h.state = 2; h.bytes = sum(h.offset, product(h.count, 16));
        owner->counters.stored_entries = h.count;
        encoded = encode_header(h); exact_write(*owner, 2, 0, encoded.data(), encoded.size()); flush_file(*owner, 2);
        write_marker(*owner, PointerIndexPhase::Validate);
        std::array<uint8_t, pointer_index_format::header_bytes> readback{};
        exact_read(*owner, 2, 0, readback.data(), readback.size(), cancel, PointerIndexPhase::Validate);
        if (readback != encoded) refuse(PointerIndexError::ChecksumMismatch, "staged header readback mismatch");
        (void)decode_header(readback, budgets, file_size(*owner, 2));
        uint64_t metadata_hash = kHashSeed;
        for (size_t i = 0; i < metadata.size();) {
            const size_t n = (std::min)(metadata.size() - i, buffer.size() * sizeof(PointerIndexEntry));
            exact_read(*owner, 2, encoded.size() + i, buffer.data(), n, cancel, PointerIndexPhase::Validate);
            metadata_hash = hash_bytes(metadata_hash, buffer.data(), n); i += n;
        }
        if (metadata_hash != h.metadata_hash) refuse(PointerIndexError::ChecksumMismatch, "staged metadata readback mismatch");
        validate_entries(*owner, 2, h, buffer, cancel);
        write_marker(*owner, PointerIndexPhase::Publish);
        for (size_t i = 0; i < 4; ++i) close_checked(*owner, i);
        remove_checked(*owner, 0); remove_checked(*owner, 1);
        poll(cancel, PointerIndexPhase::Publish, owner->counters);
        uint32_t e = 0;
        if (!owner->ops.replace(owner->ops.context, owner->files[2].path.c_str(), owner->info.token.final_path.c_str(), e))
            refuse(PointerIndexError::IoFailure, "atomic sibling replacement failed", e);
        owner->files[2].owned_path = false; --owner->counters.temporary_files;
        owner->counters.disk_bytes -= owner->files[2].bytes; owner->files[2].bytes = 0;
        result.published = true; owner->info.publication_may_have_completed = true;
        result.status = complete();
    } catch (const Failure& f) { result.status = f.status; }
    catch (...) { result.status = error(PointerIndexError::ResourceFailure, "allocation/resource failure"); }
    finish_result(result, owner);
    return result;
}

PointerIndexBuildResult recover_pointer_index(const PointerIndexRecoveryToken& token,
    const PointerIndexFileOps& ops) noexcept {
    PointerIndexBuildResult result;
    Owner* owner = nullptr;
    try {
        if (!valid_ops(ops)) refuse(PointerIndexError::InvalidArgument, "invalid recovery ops");
        owner = new Owner; owner->ops = ops; owner->budgets.max_disk_bytes = kMaxFile; make_paths(*owner, token);
        owner->info.phase = PointerIndexPhase::Recovery;
        void* h = nullptr; uint32_t e = 0;
        const bool ok = owner->ops.open(owner->ops.context, owner->files[3].path.c_str(), PointerIndexOpenMode::RecoverExclusive, h, e);
        if (h) { owner->files[3].handle = h; owner->counters.open_handles = owner->counters.peak_open_handles = 1; }
        if (!ok || !h) {
            if (!h && (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)) { result.status = complete(); finish_result(result, owner); return result; }
            refuse(PointerIndexError::IoFailure, "recovery marker is unavailable/active", e);
        }
        std::array<uint8_t, kMarkerBytes> b{};
        const uint64_t bytes = file_size(*owner, 3);
        const size_t read = static_cast<size_t>((std::min)(bytes, static_cast<uint64_t>(b.size())));
        exact_read(*owner, 3, 0, b.data(), read, {}, PointerIndexPhase::Recovery);
        bool valid = bytes == b.size() && !std::memcmp(b.data(), kMarkerMagic.data(), 8) &&
                     get32(b.data() + 8) == 1 && get32(b.data() + 12) == b.size() && zeros(b.data() + 88, 40);
        if (valid) {
            const uint64_t checksum = get64(b.data() + 80); put64(b.data() + 80, 0);
            valid = hash_bytes(kHashSeed, b.data(), b.size()) == checksum;
        }
        if (valid) {
            if (get64(b.data() + 16) != owner->info.token.transaction || get64(b.data() + 24) !=
                hash_bytes(kHashSeed, owner->info.token.final_path.data(), owner->info.token.final_path.size() * sizeof(wchar_t)))
                refuse(PointerIndexError::WrongTransaction, "marker belongs to another token/path");
            const uint32_t phase = get32(b.data() + 32);
            if (phase < 1 || phase > static_cast<uint32_t>(PointerIndexPhase::Publish)) valid = false;
            else owner->info.phase = static_cast<PointerIndexPhase>(phase);
            owner->info.pid = get32(b.data() + 36); owner->info.session = get64(b.data() + 40);
            owner->info.generation = get64(b.data() + 48);
            owner->counters.collected_entries = get64(b.data() + 56); owner->counters.stored_entries = get64(b.data() + 64);
            owner->info.publication_may_have_completed = owner->info.phase == PointerIndexPhase::Publish;
        }
        owner->info.marker_valid = valid;
        result.recovered_partial = !valid || owner->info.phase != PointerIndexPhase::Publish;
        // The persisted unique token explicitly owns these names. Even a torn
        // marker can be cleaned, but it can never authorize publication.
        for (auto& f : owner->files) { f.owned_path = true; ++owner->counters.temporary_files; }
        owner->files[3].bytes = bytes; owner->counters.disk_bytes = bytes;
        owner->counters.disk_bytes_exact = false;
        owner->counters.peak_disk_bytes = bytes;
        for (size_t i = 0; i < 3; ++i) {
            auto& f = owner->files[i];
            void* file = nullptr; uint32_t file_error = 0;
            const bool opened = owner->ops.open(owner->ops.context, f.path.c_str(), PointerIndexOpenMode::RecoverExclusive, file, file_error);
            if (file) {
                f.handle = file; ++owner->counters.open_handles;
                owner->counters.peak_open_handles = (std::max)(owner->counters.peak_open_handles, owner->counters.open_handles);
            }
            if (!opened || !file) {
                if (!file && (file_error == ERROR_FILE_NOT_FOUND || file_error == ERROR_PATH_NOT_FOUND)) {
                    f.owned_path = false; --owner->counters.temporary_files; continue;
                }
                refuse(PointerIndexError::IoFailure, "recovery sibling open failed; exact path retained", file_error);
            }
            const uint64_t extent = file_size(*owner, i);
            owner->counters.disk_bytes = sum(owner->counters.disk_bytes, extent);
            f.bytes = extent;
            owner->counters.peak_disk_bytes = (std::max)(owner->counters.peak_disk_bytes, owner->counters.disk_bytes);
        }
        owner->counters.disk_bytes_exact = true;
        owner->counters.peak_disk_bytes = owner->counters.disk_bytes; owner->counters.peak_ram_bytes = owner_ram(*owner);
        result.status = complete();
    } catch (const Failure& f) { result.status = f.status; }
    catch (...) { result.status = error(PointerIndexError::ResourceFailure, "recovery allocation failed"); }
    finish_result(result, owner);
    return result;
}

struct PointerIndex::Impl {
    Owner* owner = nullptr;
    PointerIndexSnapshot snapshot;
    Header header;
    uint64_t persistent_ram = 0;
    bool closing = false;
    mutable std::mutex mutex;
    ~Impl() { release_owner(owner); }
};
std::unique_ptr<PointerIndex::Impl> pointer_index_detail::Access::make_impl() { return std::make_unique<PointerIndex::Impl>(); }
size_t pointer_index_detail::Access::impl_bytes() noexcept { return sizeof(PointerIndex::Impl); }
PointerIndex::PointerIndex() noexcept = default;
PointerIndex::~PointerIndex() = default;
PointerIndex::PointerIndex(PointerIndex&&) noexcept = default;
PointerIndex& PointerIndex::operator=(PointerIndex&&) noexcept = default;
bool PointerIndex::is_open() const noexcept {
    if (!impl_) return false;
    std::lock_guard lock(impl_->mutex);
    return impl_->owner && !impl_->closing;
}
const PointerIndexSnapshot* PointerIndex::snapshot() const noexcept { return impl_ ? &impl_->snapshot : nullptr; }
uint64_t PointerIndex::entry_count() const noexcept { return impl_ ? impl_->header.count : 0; }
PointerIndexStatus PointerIndex::close() noexcept {
    if (!impl_) return complete();
    std::lock_guard lock(impl_->mutex);
    impl_->closing = true;
    if (!impl_->owner) return complete();
    auto status = cleanup(*impl_->owner);
    if (status) { delete impl_->owner; impl_->owner = nullptr; }
    return status;
}

PointerIndexOpenResult open_pointer_index(const std::wstring& path,
    const PointerIndexBudgets& budgets, const PointerIndexCancellation& cancel,
    const PointerIndexFileOps& ops) noexcept {
    PointerIndexOpenResult result;
    Owner* owner = nullptr;
    try {
        if (!valid_ops(ops) || !valid_path(path, 32760))
            refuse(PointerIndexError::InvalidArgument, "invalid reader path/ops");
        check_budgets(budgets);
        if (sum(sum(kRamAllowance, sizeof(Owner) + pointer_index_detail::Access::impl_bytes()),
                product(sum(path.size(), 40), sizeof(wchar_t))) > budgets.max_ram_bytes)
            refuse(PointerIndexError::BudgetExceeded, "reader path/object RAM budget");
        owner = new Owner; owner->ops = ops; owner->budgets = budgets; owner->files[0].path = path;
        const uint64_t base_ram = sum(owner_ram(*owner), pointer_index_detail::Access::impl_bytes());
        if (base_ram > budgets.max_ram_bytes) refuse(PointerIndexError::BudgetExceeded, "reader object RAM budget");
        create_file(*owner, 0, PointerIndexOpenMode::ReadImmutable);
        const uint64_t bytes = file_size(*owner, 0);
        if (bytes < pointer_index_format::header_bytes) refuse(PointerIndexError::CorruptHeader, "truncated index header");
        std::array<uint8_t, pointer_index_format::header_bytes> b{};
        exact_read(*owner, 0, 0, b.data(), b.size(), cancel, PointerIndexPhase::Validate);
        const Header header = decode_header(b, budgets, bytes);
        uint64_t ram = sum(base_ram, header.metadata);
        if (ram > budgets.max_ram_bytes) refuse(PointerIndexError::BudgetExceeded, "metadata RAM budget");
        std::vector<uint8_t> metadata(static_cast<size_t>(header.metadata));
        exact_read(*owner, 0, b.size(), metadata.data(), metadata.size(), cancel, PointerIndexPhase::Validate);
        if (hash_bytes(kHashSeed, metadata.data(), metadata.size()) != header.metadata_hash)
            refuse(PointerIndexError::ChecksumMismatch, "metadata checksum mismatch");
        auto snapshot = parse_metadata(header, metadata, budgets, ram);
        const uint64_t capacity = (std::min)((std::min)(budgets.chunk_entries, header.count), (budgets.max_ram_bytes - ram) / 16);
        if (header.count && !capacity) refuse(PointerIndexError::BudgetExceeded, "validation buffer RAM budget");
        std::vector<PointerIndexEntry> buffer(static_cast<size_t>(capacity));
        owner->counters.peak_ram_bytes = sum(ram, product(buffer.capacity(), 16));
        if (owner->counters.peak_ram_bytes > budgets.max_ram_bytes) refuse(PointerIndexError::BudgetExceeded, "validation capacity RAM budget");
        validate_entries(*owner, 0, header, buffer, cancel);
        poll(cancel, PointerIndexPhase::Validate, owner->counters);
        auto impl = pointer_index_detail::Access::make_impl();
        impl->snapshot = std::move(snapshot); impl->header = header;
        impl->persistent_ram = ram - metadata.size();
        owner->counters.stored_entries = header.count;
        result.counters = owner->counters; result.status = complete();
        impl->owner = owner; owner = nullptr;
        pointer_index_detail::Access::give(result.index, std::move(impl));
    } catch (const Failure& f) { result.status = f.status; }
    catch (...) { result.status = error(PointerIndexError::ResourceFailure, "reader allocation/resource failure"); }
    if (owner) {
        const auto cleaned = cleanup(*owner); result.counters = owner->counters;
        if (!cleaned) { result.status.cleanup_pending = true; pointer_index_detail::Access::give(result.recovery, owner); }
        else delete owner;
    }
    return result;
}

namespace {
struct Query {
    Owner& owner;
    const Header& header;
    const PointerIndexLookupLimits& limits;
    const PointerIndexCancellation& cancel;
    PointerIndexCounters counters;
    PointerIndexEntry read(uint64_t index) {
        poll(cancel, PointerIndexPhase::Lookup, counters);
        if (limits.max_read_bytes - (std::min)(limits.max_read_bytes, counters.bytes_read) < 16)
            throw Failure{{PointerIndexOutcome::Truncated, PointerIndexError::BudgetExceeded, 0, false, "lookup read limit"}};
        PointerIndexEntry entry;
        uint32_t actual = 0, e = 0;
        const bool ok = owner.ops.read(owner.ops.context, owner.files[0].handle, header.offset + index * 16, &entry, 16, actual, e);
        add_counter(counters.bytes_read, (std::min)(actual, 16u));
        if (!ok) refuse(PointerIndexError::IoFailure, "lookup read failed", e);
        if (actual != 16) refuse(PointerIndexError::ShortIo, "lookup short read", e);
        if (!valid_entry(entry, header.width)) refuse(PointerIndexError::CorruptEntries, "lookup invalid entry");
        return entry;
    }
    uint64_t bound(uint64_t value, bool upper) {
        uint64_t low = 0, high = header.count;
        while (low < high) {
            const uint64_t middle = low + (high - low) / 2;
            const auto entry = read(middle); ++counters.comparisons;
            if (entry.value < value || (upper && entry.value == value)) low = middle + 1;
            else high = middle;
        }
        return low;
    }
};
} // namespace

PointerIndexLookupResult PointerIndex::lower_bound(uint64_t value, uint64_t& ordinal,
    const PointerIndexLookupLimits& limits, const PointerIndexCancellation& cancel) const noexcept {
    PointerIndexLookupResult result;
    if (!impl_) { result.status = error(PointerIndexError::Closed, "index is closed"); return result; }
    std::lock_guard lock(impl_->mutex);
    if (!impl_->owner || impl_->closing) { result.status = error(PointerIndexError::Closed, "index is closing/closed"); return result; }
    Query query{*impl_->owner, impl_->header, limits, cancel, {}};
    try {
        poll(cancel, PointerIndexPhase::Lookup, query.counters);
        const uint64_t first = query.bound(value, false);
        poll(cancel, PointerIndexPhase::Lookup, query.counters);
        ordinal = first; result.first = first; result.output_committed = true; result.status = complete();
    } catch (const Failure& f) { result.status = f.status; }
    catch (...) { result.status = error(PointerIndexError::ResourceFailure, "lookup resource failure"); }
    result.counters = query.counters;
    return result;
}

PointerIndexLookupResult PointerIndex::range(uint64_t low, uint64_t high,
    std::vector<PointerIndexEntry>& output, const PointerIndexLookupLimits& limits,
    const PointerIndexCancellation& cancel) const noexcept {
    PointerIndexLookupResult result;
    if (!impl_) { result.status = error(PointerIndexError::Closed, "index is closed"); return result; }
    std::lock_guard lock(impl_->mutex);
    if (!impl_->owner || impl_->closing) { result.status = error(PointerIndexError::Closed, "index is closing/closed"); return result; }
    Query query{*impl_->owner, impl_->header, limits, cancel, {}};
    try {
        if (low > high) refuse(PointerIndexError::InvalidArgument, "reversed lookup range");
        poll(cancel, PointerIndexPhase::Lookup, query.counters);
        const uint64_t first = query.bound(low, false), end = query.bound(high, true);
        result.first = first; result.matches = end - first; result.matches_known = true;
        const uint64_t available = impl_->owner->budgets.max_ram_bytes - impl_->persistent_ram;
        const uint64_t cap = (std::min)((std::min)(limits.max_results, result.matches),
            (std::min)(limits.max_ram_bytes, available) / sizeof(PointerIndexEntry));
        if (cap > SIZE_MAX / sizeof(PointerIndexEntry)) refuse(PointerIndexError::InvalidArgument, "lookup result byte overflow");
        std::vector<PointerIndexEntry> pending_output;
        pending_output.reserve(static_cast<size_t>(cap));
        query.counters.peak_ram_bytes = pending_output.capacity() * sizeof(PointerIndexEntry);
        if (query.counters.peak_ram_bytes > limits.max_ram_bytes || query.counters.peak_ram_bytes > available)
            refuse(PointerIndexError::BudgetExceeded, "lookup result capacity RAM budget");
        for (uint64_t i = 0; i < cap; ++i) {
            if (limits.max_read_bytes - query.counters.bytes_read < 16) break;
            const auto entry = query.read(first + i);
            if (entry.value < low || entry.value > high || (!pending_output.empty() && !less_entry(pending_output.back(), entry)))
                refuse(PointerIndexError::CorruptEntries, "lookup changed/unsorted range");
            pending_output.push_back(entry);
        }
        poll(cancel, PointerIndexPhase::Lookup, query.counters);
        const bool truncated = pending_output.size() != result.matches;
        query.counters.stored_entries = pending_output.size();
        output.swap(pending_output); result.output_committed = true;
        result.status = truncated ? PointerIndexStatus{PointerIndexOutcome::Truncated, PointerIndexError::BudgetExceeded, 0, false, "bounded lookup prefix"} : complete();
    } catch (const Failure& f) { result.status = f.status; }
    catch (...) { result.status = error(PointerIndexError::ResourceFailure, "lookup allocation/resource failure"); }
    result.counters = query.counters;
    return result;
}
PointerIndexStatus PointerIndex::root_for_slot(uint64_t slot, PointerIndexRoot& output) const noexcept {
    if (!impl_) return error(PointerIndexError::Closed, "index is closed");
    std::lock_guard lock(impl_->mutex);
    if (!impl_->owner || impl_->closing) return error(PointerIndexError::Closed, "index is closed");
    const auto& modules = impl_->snapshot.modules;
    for (size_t i = 0; i < modules.size(); ++i) {
        const auto& module = modules[i];
        if (slot >= module.base && slot - module.base < module.size &&
            std::binary_search(module.root_rvas.begin(), module.root_rvas.end(), slot - module.base)) {
            output = {static_cast<uint32_t>(i), slot - module.base}; return complete();
        }
    }
    return error(PointerIndexError::InvalidArgument, "slot is not a declared module-relative root");
}
PointerIndexStatus rebase_pointer_index_root(const PointerIndexSnapshot& saved,
    const PointerIndexRoot& root, const PointerIndexSnapshot& current, uint64_t& slot) noexcept {
    try {
        PointerIndexBudgets bounds;
        bounds.max_modules = 4096; bounds.max_roots = UINT64_MAX; bounds.max_metadata_bytes = SIZE_MAX;
        (void)metadata_size(saved, bounds); (void)metadata_size(current, bounds);
        if (saved.pointer_width != current.pointer_width || root.module >= saved.modules.size())
            refuse(PointerIndexError::InvalidArgument, "recipe width/module mismatch");
        const auto& old = saved.modules[root.module];
        if (!std::binary_search(old.root_rvas.begin(), old.root_rvas.end(), root.rva))
            refuse(PointerIndexError::InvalidArgument, "recipe root not declared");
        const PointerIndexModule* match = nullptr;
        for (const auto& module : current.modules) {
            if (module.name == old.name && module.path == old.path && module.size == old.size && module.build == old.build) {
                if (match) refuse(PointerIndexError::InvalidArgument, "ambiguous recipe build/path");
                match = &module;
            }
        }
        if (!match || !std::binary_search(match->root_rvas.begin(), match->root_rvas.end(), root.rva))
            refuse(PointerIndexError::InvalidArgument, "checked recipe build/root is unavailable");
        slot = match->base + root.rva;
        return complete();
    } catch (const Failure& f) { return f.status; }
    catch (...) { return error(PointerIndexError::ResourceFailure, "recipe resource failure"); }
}

} // namespace hx
