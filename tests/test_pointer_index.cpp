#include "test_pointer_index.hpp"
#include "../tool/pointer_index.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace hx;
using Check = std::function<void(bool, const std::string&)>;

void require(bool value) { if (!value) throw std::runtime_error("pointer-index fixture I/O failed"); }
std::vector<uint8_t> read_file(const std::wstring& path) {
    auto ops = PointerIndexFileOps::win32(); void* h = nullptr; uint32_t e = 0;
    require(ops.open(nullptr, path.c_str(), PointerIndexOpenMode::ReadImmutable, h, e));
    uint64_t size = 0; require(ops.size(nullptr, h, size, e) && size <= 1024 * 1024);
    std::vector<uint8_t> bytes(static_cast<size_t>(size)); uint32_t n = 0;
    const bool ok = ops.read(nullptr, h, 0, bytes.data(), static_cast<uint32_t>(bytes.size()), n, e);
    const bool closed = ops.close(nullptr, h, e);
    require(ok && n == bytes.size() && closed); return bytes;
}
void write_file(const std::wstring& path, const std::vector<uint8_t>& bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(h != INVALID_HANDLE_VALUE);
    DWORD n = 0; const bool written = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr) != FALSE;
    const bool flushed = FlushFileBuffers(h) != FALSE, closed = CloseHandle(h) != FALSE;
    require(written && n == bytes.size() && flushed && closed);
}
bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
uint64_t get64(const std::vector<uint8_t>& bytes, size_t at) {
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) value |= static_cast<uint64_t>(bytes.at(at + i)) << (8 * i);
    return value;
}
void put64(std::vector<uint8_t>& bytes, size_t at, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) bytes.at(at + i) = static_cast<uint8_t>(value >> (8 * i));
}
void put32(std::vector<uint8_t>& bytes, size_t at, uint32_t value) {
    for (size_t i = 0; i < 4; ++i) bytes.at(at + i) = static_cast<uint8_t>(value >> (8 * i));
}
uint64_t checksum(const uint8_t* data, size_t count) {
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < count; ++i) hash = (hash ^ data[i]) * 1099511628211ull;
    return hash;
}
void fix_header(std::vector<uint8_t>& bytes) {
    put64(bytes, 112, 0); put64(bytes, 112, checksum(bytes.data(), pointer_index_format::header_bytes));
}
void fix_payload(std::vector<uint8_t>& bytes) {
    const size_t meta = static_cast<size_t>(get64(bytes, 64)), offset = static_cast<size_t>(get64(bytes, 80));
    require(offset <= bytes.size() && pointer_index_format::header_bytes + meta == offset);
    put64(bytes, 96, checksum(bytes.data() + pointer_index_format::header_bytes, meta));
    put64(bytes, 104, checksum(bytes.data() + offset, bytes.size() - offset)); fix_header(bytes);
}
struct Fixture {
    std::wstring stem;
    std::vector<std::wstring> paths;
    uint64_t next = 1;
    Fixture() {
        std::array<wchar_t, 32768> temp{};
        const DWORD n = GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
        require(n && n < temp.size());
        stem = std::wstring(temp.data()) + L"kilo\\b1-index-test-" + std::to_wstring(GetCurrentProcessId()) +
               L"-" + std::to_wstring(GetTickCount64()) + L"-";
    }
    std::wstring file() { auto path = stem + std::to_wstring(next++) + L".idx"; paths.push_back(path); return path; }
    PointerIndexRecoveryToken token(const std::wstring& final) {
        PointerIndexRecoveryToken token{final, next++};
        std::wstring suffix = L".b1-";
        constexpr wchar_t hex[] = L"0123456789abcdef";
        for (int i = 15; i >= 0; --i) suffix.push_back(hex[(token.transaction >> (i * 4)) & 15]);
        for (const auto* tail : {L".a", L".b", L".stage", L".pending"}) paths.push_back(final + suffix + tail);
        return token;
    }
    std::wstring sibling(const PointerIndexRecoveryToken& token, const wchar_t* tail) {
        std::wstring suffix = L".b1-";
        constexpr wchar_t hex[] = L"0123456789abcdef";
        for (int i = 15; i >= 0; --i) suffix.push_back(hex[(token.transaction >> (i * 4)) & 15]);
        return token.final_path + suffix + tail;
    }
    ~Fixture() { for (const auto& path : paths) DeleteFileW(path.c_str()); }
};
PointerIndexSnapshot snapshot(uint64_t base = 0x140000000ull) {
    PointerIndexSnapshot s;
    s.pid = 42; s.session = 701; s.generation = 3; s.pointer_width = 8;
    PointerIndexModule module;
    module.base = base; module.size = 0x10000; module.name = "fixture.exe";
    module.path = "C:/checked/fixture.exe"; module.root_rvas = {0x1000, 0x1100};
    module.build.checked = true; module.build.machine = IMAGE_FILE_MACHINE_AMD64;
    module.build.timestamp = 0x12345678; module.build.checksum = 0xabcdef;
    module.build.image_size = module.size;
    for (size_t i = 0; i < module.build.hash.size(); ++i) module.build.hash[i] = static_cast<uint8_t>(i + 1);
    s.modules.push_back(std::move(module)); return s;
}
std::vector<PointerIndexEntry> entries(size_t count = 53) {
    std::vector<PointerIndexEntry> out;
    for (size_t i = 0; i < count; ++i)
        out.push_back({0x2000 + (i * 7) % 13, 0x140001000ull + ((i * 11) % 31) * 8});
    if (count > 3) { out.push_back(out[3]); out.push_back(out[1]); }
    out.push_back({0, 0x8000}); out.push_back({UINT64_MAX, 0x9000});
    return out;
}
std::vector<PointerIndexEntry> sorted_unique(std::vector<PointerIndexEntry> data) {
    std::sort(data.begin(), data.end(), [](const auto& a, const auto& b) {
        return a.value < b.value || (a.value == b.value && a.slot < b.slot);
    });
    data.erase(std::unique(data.begin(), data.end()), data.end()); return data;
}
struct Stream {
    const std::vector<PointerIndexEntry>& entries;
    size_t offset = 0, batch = SIZE_MAX, calls = 0;
    PointerIndexProduce forced = PointerIndexProduce::More;
    size_t force_call = 0;
    static PointerIndexProduce next(void* context, std::span<PointerIndexEntry> output, size_t& count) noexcept {
        auto& self = *static_cast<Stream*>(context); ++self.calls;
        if (self.force_call == self.calls) {
            count = self.forced == PointerIndexProduce::More ? 0 : output.size() + 1;
            if (self.forced == PointerIndexProduce::Cancelled || self.forced == PointerIndexProduce::Error) count = 0;
            return self.forced;
        }
        count = (std::min)((std::min)(self.entries.size() - self.offset, output.size()), self.batch);
        if (count) std::copy_n(self.entries.data() + self.offset, count, output.data());
        self.offset += count;
        return self.offset == self.entries.size() ? PointerIndexProduce::End : PointerIndexProduce::More;
    }
    PointerIndexProducer producer() { return {this, next}; }
};
struct GeneratedStream {
    uint64_t count = 0, offset = 0;
    static PointerIndexProduce next(void* p, std::span<PointerIndexEntry> output, size_t& n) noexcept {
        auto& self = *static_cast<GeneratedStream*>(p);
        n = static_cast<size_t>((std::min)(self.count - self.offset, static_cast<uint64_t>(output.size())));
        for (size_t i = 0; i < n; ++i) {
            output[i] = {(self.count - self.offset) * 37, 0x150000000ull + self.offset * 8};
            ++self.offset;
        }
        return self.offset == self.count ? PointerIndexProduce::End : PointerIndexProduce::More;
    }
};
enum class Op : size_t { Open, Size, Read, Write, Resize, Flush, Close, Remove, Rename, Count };
enum class Fault { Fail, ShortTrue, PartialFalse, Corrupt, AcquiredHandle };
// This seam invokes real native file operations, not a model of the builder.
// Short/partial I/O changes the actual temporary file, and failed releases leave
// the actual native handle/path owned for the production retry implementation.
struct FaultOps {
    PointerIndexFileOps native = PointerIndexFileOps::win32();
    std::array<size_t, static_cast<size_t>(Op::Count)> calls{};
    Op operation = Op::Count;
    size_t nth = 0;
    bool persistent = false;
    bool hold_removes = false;
    Fault fault = Fault::Fail;
    uint32_t failure = ERROR_DISK_FULL;
    bool hit(Op op) noexcept {
        const size_t n = ++calls[static_cast<size_t>(op)];
        return operation == op && nth && (persistent ? n >= nth : n == nth);
    }
    void arm(Op op, size_t n, Fault mode = Fault::Fail, bool keep = false) {
        operation = op; nth = n; fault = mode; persistent = keep;
    }
    void clear() { operation = Op::Count; nth = 0; persistent = false; hold_removes = false; }
    void reset() { clear(); calls = {}; }
    static bool open(void* p, const wchar_t* path, PointerIndexOpenMode mode, void*& h, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Open)) {
            h = nullptr;
            if (self.fault == Fault::AcquiredHandle) {
                if (!self.native.open(nullptr, path, mode, h, e)) return false;
            }
            e = self.failure; return false;
        }
        return self.native.open(nullptr, path, mode, h, e);
    }
    static bool size(void* p, void* h, uint64_t& bytes, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Size)) { e = self.failure; return false; }
        return self.native.size(nullptr, h, bytes, e);
    }
    static bool read(void* p, void* h, uint64_t offset, void* data, uint32_t bytes, uint32_t& n, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Read)) {
            n = 0;
            if (self.fault == Fault::Fail) { e = self.failure; return false; }
            const uint32_t actual = self.fault == Fault::Corrupt ? bytes : bytes / 2;
            if (!self.native.read(nullptr, h, offset, data, actual, n, e)) return false;
            if (self.fault == Fault::Corrupt && n) static_cast<uint8_t*>(data)[0] ^= 0x40;
            if (self.fault == Fault::PartialFalse) { e = self.failure; return false; }
            return true;
        }
        return self.native.read(nullptr, h, offset, data, bytes, n, e);
    }
    static bool write(void* p, void* h, uint64_t offset, const void* data, uint32_t bytes, uint32_t& n, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Write)) {
            n = 0;
            if (self.fault == Fault::Fail) { e = self.failure; return false; }
            if (!self.native.write(nullptr, h, offset, data, bytes / 2, n, e)) return false;
            if (self.fault == Fault::PartialFalse) { e = self.failure; return false; }
            return true;
        }
        return self.native.write(nullptr, h, offset, data, bytes, n, e);
    }
    static bool resize(void* p, void* h, uint64_t bytes, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Resize)) { e = self.failure; return false; }
        return self.native.resize(nullptr, h, bytes, e);
    }
    static bool flush(void* p, void* h, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Flush)) { e = self.failure; return false; }
        return self.native.flush(nullptr, h, e);
    }
    static bool close(void* p, void* h, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Close)) { e = self.failure; return false; }
        return self.native.close(nullptr, h, e);
    }
    static bool remove(void* p, const wchar_t* path, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Remove) || self.hold_removes) { e = self.failure; return false; }
        return self.native.remove(nullptr, path, e);
    }
    static bool replace(void* p, const wchar_t* stage, const wchar_t* final, uint32_t& e) noexcept {
        auto& self = *static_cast<FaultOps*>(p);
        if (self.hit(Op::Rename)) { e = self.failure; return false; }
        return self.native.replace(nullptr, stage, final, e);
    }
    static PointerIndexFileOps table(const std::shared_ptr<FaultOps>& self) {
        PointerIndexFileOps ops;
        ops.owner = self; ops.context = self.get(); ops.open = open; ops.size = size; ops.read = read; ops.write = write;
        ops.resize = resize; ops.flush = flush; ops.close = close; ops.remove = remove; ops.replace = replace; return ops;
    }
};
struct Cancel {
    PointerIndexPhase phase = PointerIndexPhase::Collect;
    size_t nth = 1, calls = 0;
    uint64_t min_comparisons = 0;
    FaultOps* arm_remove = nullptr;
    static bool requested(void* p, PointerIndexPhase phase, const PointerIndexCounters& counters) noexcept {
        auto& self = *static_cast<Cancel*>(p);
        if (phase != self.phase) return false;
        if (++self.calls < self.nth || counters.comparisons < self.min_comparisons) return false;
        if (self.arm_remove) self.arm_remove->arm(Op::Remove, self.arm_remove->calls[static_cast<size_t>(Op::Remove)] + 1, Fault::Fail, true);
        return true;
    }
    PointerIndexCancellation cancellation() { return {this, requested}; }
};
PointerIndexBudgets budgets() {
    PointerIndexBudgets b;
    b.max_ram_bytes = 64 * 1024; b.max_entries = 8192; b.max_disk_bytes = 1024 * 1024;
    b.max_metadata_bytes = 4096; b.chunk_entries = 7; return b;
}
PointerIndexBuildResult build(Fixture& fixture, const std::wstring& file, const PointerIndexSnapshot& meta,
    const std::vector<PointerIndexEntry>& data, const PointerIndexBudgets& b = budgets(),
    const PointerIndexCancellation& cancel = {}, const PointerIndexFileOps& ops = PointerIndexFileOps::win32()) {
    Stream stream{data}; stream.batch = 3;
    return build_pointer_index(fixture.token(file), meta, stream.producer(), b, cancel, ops);
}

void normal_tests(Fixture& fixture, const Check& check) {
    const auto meta = snapshot(); const auto data = entries(); const auto expected = sorted_unique(data);
    const auto file = fixture.file(); const auto b = budgets();
    auto built = build(fixture, file, meta, data, b);
    check(built.status && built.published && !built.recovery.pending(), "B1: complete staged publication has no cleanup debt");
    check(built.counters.collected_entries == data.size() && built.counters.stored_entries == expected.size() &&
          built.counters.duplicate_entries == data.size() - expected.size(), "B1: exact input/unique/duplicate counters across runs");
    check(built.counters.sorted_runs > 1 && built.counters.merge_passes > 1 &&
          built.counters.peak_ram_bytes <= b.max_ram_bytes && built.counters.peak_disk_bytes <= b.max_disk_bytes &&
          built.counters.peak_open_handles <= 4 && !built.counters.open_handles && !built.counters.temporary_files &&
          !built.counters.disk_bytes, "B1: explicit bounded chunk/merge resources retire exactly");
    auto opened = open_pointer_index(file, b);
    check(opened.status && opened.index.is_open() && opened.index.entry_count() == expected.size() &&
          *opened.index.snapshot() == meta, "B1: checked immutable metadata round trips with sorted disk entries");
    std::vector<PointerIndexEntry> output{{17, 18}};
    PointerIndexLookupLimits limits; limits.max_results = 8192; limits.max_ram_bytes = 64 * 1024;
    auto found = opened.index.range(0, UINT64_MAX, output, limits);
    check(found.status && found.output_committed && found.matches_known && found.matches == expected.size() && output == expected,
          "B1: full inclusive range including zero/UINT64_MAX is ordered value then slot");
    for (uint64_t value : {0ull, 1ull, 0x2000ull, 0x2006ull, 0x2010ull, UINT64_MAX}) {
        uint64_t ordinal = UINT64_MAX;
        const auto lb = opened.index.lower_bound(value, ordinal, limits);
        const auto wanted = std::lower_bound(expected.begin(), expected.end(), value,
            [](const auto& entry, uint64_t v) { return entry.value < v; });
        check(lb.status && ordinal == static_cast<uint64_t>(wanted - expected.begin()) && lb.counters.bytes_read <= 16 * 8,
              "B1: disk lower_bound is exact and logarithmic");
    }
    limits.max_results = 2;
    found = opened.index.range(0x2000, 0x200c, output, limits);
    check(found.status.outcome == PointerIndexOutcome::Truncated && found.output_committed && output.size() == 2 &&
          output[0].value == 0x2000 && found.matches > output.size(), "B1: lookup result limit commits only bounded sorted prefix");
    limits.max_results = 8192; limits.max_ram_bytes = 16;
    found = opened.index.range(0, UINT64_MAX, output, limits);
    check(found.status.outcome == PointerIndexOutcome::Truncated && output.size() == 1 && found.counters.peak_ram_bytes <= 16,
          "B1: lookup RAM quota bounds actual result buffer");
    limits.max_read_bytes = 0; const auto previous = output;
    found = opened.index.range(0, UINT64_MAX, output, limits);
    check(found.status.outcome == PointerIndexOutcome::Truncated && !found.output_committed && !found.matches_known && output == previous,
          "B1: binary-search read limit does not commit an unknown prefix");
    uint64_t ordinal = 99;
    auto lb = opened.index.lower_bound(0x2001, ordinal, limits);
    check(lb.status.outcome == PointerIndexOutcome::Truncated && ordinal == 99, "B1: limited lower_bound preserves ordinal output");
    limits = {}; limits.max_results = 8192; limits.max_read_bytes = 16 * 14;
    found = opened.index.range(0, UINT64_MAX, output, limits);
    check(found.status.outcome == PointerIndexOutcome::Truncated && found.output_committed &&
          found.counters.bytes_read <= limits.max_read_bytes, "B1: range read quota bounds both probes and materialization");
    found = opened.index.range(7, 6, output);
    check(found.status.outcome == PointerIndexOutcome::Error, "B1: reversed range is refused");
    PointerIndexRoot root{77, 88};
    check(opened.index.root_for_slot(meta.modules[0].base + 0x1000, root) && root == PointerIndexRoot{0, 0x1000},
          "B1: only declared module-relative root slots produce recipe metadata");
    auto invalid_root = opened.index.root_for_slot(meta.modules[0].base + 0x1001, root);
    check(!invalid_root && root == PointerIndexRoot{0, 0x1000}, "B1: undeclared root output remains unchanged");
    check(opened.index.close() && !opened.index.is_open(), "B1: explicit reader close retires held immutable file handle");
    found = opened.index.range(0, 1, output);
    check(found.status.error == PointerIndexError::Closed, "B1: closed lookup is refused");

    const auto empty = fixture.file(); const std::vector<PointerIndexEntry> none;
    auto no_modules = meta; no_modules.modules.clear(); auto zero = b; zero.max_entries = 0;
    built = build(fixture, empty, no_modules, none, zero);
    opened = open_pointer_index(empty, zero); output = {{77, 88}};
    found = opened.index.range(0, UINT64_MAX, output, PointerIndexLookupLimits{0, 0, 0});
    ordinal = 99; lb = opened.index.lower_bound(UINT64_MAX, ordinal, PointerIndexLookupLimits{0, 0, 0});
    check(built.status && opened.status && found.status && output.empty() && lb.status && ordinal == 0,
          "B1: valid empty module/entry index requires no lookup I/O or result RAM");
    opened.index.close();

    auto x86 = snapshot(0x400000); x86.pointer_width = 4; x86.modules[0].build.machine = IMAGE_FILE_MACHINE_I386;
    const std::vector<PointerIndexEntry> data32{{UINT32_MAX, UINT32_MAX - 3}, {0, 0x401000}, {7, 0x400004}};
    const auto file32 = fixture.file(); built = build(fixture, file32, x86, data32); opened = open_pointer_index(file32);
    found = opened.index.range(0, UINT64_MAX, output);
    check(built.status && opened.status && found.status && output == sorted_unique(data32), "B1: x86 pointer width is independent of x64 host");
    opened.index.close();

    auto large_b = b; large_b.max_ram_bytes = 16 * 1024; large_b.chunk_entries = 128;
    auto large_data = entries(4096); const auto large = fixture.file();
    built = build(fixture, large, meta, large_data, large_b); opened = open_pointer_index(large, large_b);
    ordinal = 0; lb = opened.index.lower_bound(UINT64_MAX, ordinal);
    check(built.status && opened.status && lb.status && built.counters.peak_ram_bytes <= large_b.max_ram_bytes &&
          opened.counters.peak_ram_bytes <= large_b.max_ram_bytes && lb.counters.bytes_read <= 16 * 13,
          "B1: bounded disk lookup does not load all input entries into RAM");
    opened.index.close();

    GeneratedStream generated{8192}; const auto streamed_file = fixture.file();
    built = build_pointer_index(fixture.token(streamed_file), meta, {&generated, GeneratedStream::next}, large_b);
    opened = open_pointer_index(streamed_file, large_b); ordinal = 99;
    lb = opened.index.lower_bound(UINT64_MAX, ordinal);
    check(built.status && opened.status && lb.status && ordinal == generated.count &&
          opened.index.entry_count() * sizeof(PointerIndexEntry) > large_b.max_ram_bytes &&
          built.counters.peak_ram_bytes <= large_b.max_ram_bytes && opened.counters.peak_ram_bytes <= large_b.max_ram_bytes,
          "B1: allocation-free producer builds/looks up an index larger than the entire RAM budget");
    opened.index.close();

    const auto frozen_file = fixture.file(); auto input_meta = meta; auto input_token = fixture.token(frozen_file);
    auto input_ops = PointerIndexFileOps::win32();
    struct Mutation {
        Stream stream;
        PointerIndexSnapshot& meta;
        PointerIndexRecoveryToken& token;
        PointerIndexFileOps& ops;
        std::wstring redirect;
        bool changed = false;
    } mutation{Stream{data}, input_meta, input_token, input_ops, fixture.file()};
    const auto next = [](void* p, std::span<PointerIndexEntry> output_span, size_t& produced) noexcept {
        auto& state = *static_cast<Mutation*>(p);
        if (!state.changed) {
            state.changed = true; state.meta.generation = 0; state.meta.pointer_width = 4; state.meta.modules.clear();
            state.token.final_path.swap(state.redirect); ++state.token.transaction;
            state.ops.open = nullptr; state.ops.write = nullptr;
        }
        return Stream::next(&state.stream, output_span, produced);
    };
    built = build_pointer_index(input_token, input_meta, {&mutation, next}, b, {}, input_ops);
    opened = open_pointer_index(frozen_file, b);
    check(built.status && opened.status && *opened.index.snapshot() == meta && !exists(input_token.final_path),
          "B1: metadata/token/operation table are captured before callbacks; no late alias drift changes sibling publication");
    opened.index.close();
}

void malformed_tests(Fixture& fixture, const Check& check) {
    const auto file = fixture.file(); require(static_cast<bool>(build(fixture, file, snapshot(), entries()).status));
    const auto original = read_file(file); const size_t offset = static_cast<size_t>(get64(original, 80));
    const auto corrupt = fixture.file();
    const auto test = [&](std::vector<uint8_t> data, const char* name, bool repair_header = true) {
        if (repair_header && data.size() >= pointer_index_format::header_bytes) fix_header(data);
        write_file(corrupt, data); auto result = open_pointer_index(corrupt, budgets());
        check(result.status.outcome == PointerIndexOutcome::Error && !result.index.is_open() && !result.recovery.pending(),
              std::string("B1: malformed index refused: ") + name);
    };
    auto data = original;
    for (uint32_t state : {0u, 1u, 3u}) { data = original; put32(data, 16, state); test(data, "non-complete state"); }
    data = original; std::memcpy(data.data(), "HEXPTR1", 7); test(data, "legacy recipe magic never interpreted as index");
    data = original; put32(data, 8, 2); test(data, "unsupported version");
    data = original; put32(data, 12, 159); test(data, "header size");
    data = original; put32(data, 20, 8); test(data, "entry size");
    data = original; put32(data, 24, 3); test(data, "pointer width");
    data = original; put32(data, 32, 0); test(data, "missing PID");
    data = original; put64(data, 40, 0); test(data, "missing session");
    data = original; put64(data, 48, 0); test(data, "missing generation");
    data = original; put64(data, 56, 0); test(data, "missing transaction");
    data = original; data[128] = 1; test(data, "unknown reserved bits");
    data = original; data[112] ^= 1; test(data, "header checksum", false);
    data = original; put64(data, 72, UINT64_MAX); test(data, "count multiplication overflow");
    data = original; put64(data, 64, UINT64_MAX); test(data, "metadata addition overflow");
    data = original; put64(data, 120, UINT64_MAX); test(data, "root byte overflow");
    data = original; put32(data, 28, UINT32_MAX); test(data, "module count/header bytes");
    data = original; put64(data, 80, offset - 1); test(data, "entries offset");
    data = original; put64(data, 88, UINT64_MAX); test(data, "file byte arithmetic");
    data = original; put64(data, 72, get64(data, 72) + 1); test(data, "count exceeds actual exact bytes");
    data = original; data.resize(159); test(data, "truncated fixed header", false);
    data = original; data.pop_back(); test(data, "truncated entry body");
    data = original; data.push_back(1); test(data, "unexpected trailing bytes");
    data = original; data[96] ^= 1; test(data, "metadata checksum");
    data = original; data[104] ^= 1; test(data, "entry checksum");
    data = original; put64(data, 120, 1); test(data, "root total mismatch");
    data = original; put32(data, 160, UINT32_MAX); fix_payload(data); test(data, "module record byte count");
    data = original; put32(data, 172, UINT32_MAX); fix_payload(data); test(data, "module root record count");
    data = original; put32(data, 164, UINT32_MAX); fix_payload(data); test(data, "module string count");
    data = original; put32(data, 204, 0); fix_payload(data); test(data, "unchecked identity flag");
    data = original; data[248] = 1; fix_payload(data); test(data, "module reserved flags");
    data = original; put64(data, 176, UINT64_MAX - 7); fix_payload(data); test(data, "module base plus size overflow");
    data = original; put64(data, 208, 19); fix_payload(data); test(data, "build image size disagreement");
    data = original; std::fill_n(data.begin() + 216, 32, uint8_t{0}); fix_payload(data); test(data, "missing checked build hash");
    data = original; data[256] = 0; fix_payload(data); test(data, "NUL name");
    data = original; data[256] = 0xff; fix_payload(data); test(data, "invalid UTF-8 metadata");
    data = original; put64(data, offset - 16, 0x10000 - 7); fix_payload(data); test(data, "root RVA span beyond module");
    data = original; put64(data, offset - 8, get64(data, offset - 16)); fix_payload(data); test(data, "duplicate root RVAs");
    data = original; std::copy_n(data.begin() + static_cast<ptrdiff_t>(offset), 16, data.begin() + static_cast<ptrdiff_t>(offset + 16));
    fix_payload(data); test(data, "duplicate final (value,slot) pair");
    data = original; std::swap_ranges(data.begin() + static_cast<ptrdiff_t>(offset), data.begin() + static_cast<ptrdiff_t>(offset + 16),
                                    data.begin() + static_cast<ptrdiff_t>(offset + 16));
    fix_payload(data); test(data, "out-of-order entries with otherwise valid checksums");
    data = original; put64(data, offset + 8, UINT64_MAX); fix_payload(data); test(data, "slot pointer-size arithmetic overflow");
    check(read_file(file) == original, "B1: malformed-file validation never mutates the original index");
}

void budget_cancel_tests(Fixture& fixture, const Check& check) {
    const auto file = fixture.file(); const auto meta = snapshot(); const auto data = entries();
    auto healthy = build(fixture, file, meta, data); require(static_cast<bool>(healthy.status));
    const auto prior = read_file(file);
    const auto refuse_budget = [&](PointerIndexBudgets b, const char* name, PointerIndexOutcome wanted = PointerIndexOutcome::Error) {
        auto result = build(fixture, file, meta, data, b);
        check(result.status.outcome == wanted && !result.published && !result.recovery.pending() && read_file(file) == prior,
              std::string("B1: prior final preserved on ") + name);
    };
    auto b = budgets(); b.max_entries = data.size() - 1; refuse_budget(b, "input entry cap", PointerIndexOutcome::Truncated);
    b = budgets(); b.max_entries = 0; refuse_budget(b, "zero input cap", PointerIndexOutcome::Truncated);
    b = budgets(); b.max_ram_bytes = 48; refuse_budget(b, "RAM quota");
    b = budgets(); b.max_disk_bytes = healthy.counters.peak_disk_bytes - 1; refuse_budget(b, "peak merge/stage disk quota");
    b = budgets(); b.max_metadata_bytes = 0; refuse_budget(b, "metadata quota");
    b = budgets(); b.max_modules = 0; refuse_budget(b, "module quota");
    b = budgets(); b.max_roots = 1; refuse_budget(b, "root quota");
    b = budgets(); b.chunk_entries = 2; refuse_budget(b, "too-small merge buffer");
    b = budgets(); b.max_entries = UINT64_MAX; refuse_budget(b, "configured count arithmetic overflow");
    b = budgets(); b.max_disk_bytes = UINT64_MAX; refuse_budget(b, "configured signed file offset overflow");
    const auto token = fixture.token(file);
    for (PointerIndexProduce forced : {PointerIndexProduce::More, PointerIndexProduce::End, PointerIndexProduce::Error, PointerIndexProduce::Cancelled}) {
        Stream stream{data}; stream.force_call = 1; stream.forced = forced;
        auto result = build_pointer_index(token, meta, stream.producer(), budgets());
        check(result.status.outcome == (forced == PointerIndexProduce::Cancelled ? PointerIndexOutcome::Cancelled : PointerIndexOutcome::Error) &&
              !result.published && read_file(file) == prior, "B1: producer cancellation/stall/overreported count is never partially published");
    }
    for (PointerIndexPhase phase : {PointerIndexPhase::Collect, PointerIndexPhase::Sort, PointerIndexPhase::Merge,
                                    PointerIndexPhase::Validate, PointerIndexPhase::Publish}) {
        Cancel cancel; cancel.phase = phase; cancel.nth = 2;
        if (phase == PointerIndexPhase::Publish) cancel.nth = 1;
        auto result = build(fixture, file, meta, data, budgets(), cancel.cancellation());
        check(result.status.outcome == PointerIndexOutcome::Cancelled && !result.published && !result.recovery.pending() && read_file(file) == prior,
              "B1: cancellation in collect/sort/merge/validate/pre-rename preserves prior final");
    }
    Cancel sorting; sorting.phase = PointerIndexPhase::Sort; sorting.min_comparisons = 1;
    b = budgets(); b.chunk_entries = 256;
    auto result = build(fixture, file, meta, entries(200), b, sorting.cancellation());
    check(result.status.outcome == PointerIndexOutcome::Cancelled && result.counters.comparisons > 0 && read_file(file) == prior,
          "B1: cancellation is observed inside in-place sort, not only before it");
    auto opened = open_pointer_index(file, budgets()); require(static_cast<bool>(opened.status));
    std::vector<PointerIndexEntry> output{{123, 456}}, before = output;
    Cancel lookup; lookup.phase = PointerIndexPhase::Lookup; lookup.nth = 3;
    auto found = opened.index.range(0, UINT64_MAX, output, {}, lookup.cancellation());
    check(found.status.outcome == PointerIndexOutcome::Cancelled && !found.output_committed && output == before && found.counters.bytes_read,
          "B1: lookup cancellation during probes is transactional");
    lookup.calls = 0; uint64_t ordinal = 77;
    found = opened.index.lower_bound(0x2001, ordinal, {}, lookup.cancellation());
    check(found.status.outcome == PointerIndexOutcome::Cancelled && ordinal == 77, "B1: cancelled lower_bound preserves output");
    opened.index.close();
    Cancel validation; validation.phase = PointerIndexPhase::Validate; validation.nth = 3;
    opened = open_pointer_index(file, budgets(), validation.cancellation());
    check(opened.status.outcome == PointerIndexOutcome::Cancelled && !opened.index.is_open() && !opened.recovery.pending(),
          "B1: bounded open-validation cancellation closes its actual native handle");
    auto invalid = meta; invalid.modules[0].build.checked = false;
    result = build(fixture, file, invalid, data);
    check(!result.status && !result.published && read_file(file) == prior, "B1: unchecked module identity is refused before collection");
    invalid = meta; invalid.modules.push_back(invalid.modules[0]);
    result = build(fixture, file, invalid, data);
    check(!result.status, "B1: overlapping/duplicate checked modules are refused");
    auto bad_entries = data; bad_entries[0].slot = UINT64_MAX;
    result = build(fixture, file, meta, bad_entries);
    check(result.status.error == PointerIndexError::InvalidEntry && read_file(file) == prior, "B1: producer slot-span overflow is refused");
    for (const auto* tail : {L".a", L".b", L".stage"}) {
        const auto occupied = fixture.token(file); const auto other = fixture.sibling(occupied, tail);
        const std::vector<uint8_t> other_bytes{1, 2, 3, 4}; write_file(other, other_bytes);
        Stream source{data};
        result = build_pointer_index(occupied, meta, source.producer(), budgets());
        auto recovery = recover_pointer_index(occupied);
        check(result.status.outcome == PointerIndexOutcome::Error && !result.published && !result.recovery.pending() &&
              recovery.status && read_file(other) == other_bytes && !exists(fixture.sibling(occupied, L".pending")) && read_file(file) == prior,
              "B1: preexisting sibling never becomes owned, and absent-marker recovery never deletes it");
    }
    Stream source{data};
    result = build_pointer_index({L"relative.idx", 1}, meta, source.producer(), budgets());
    check(result.status.error == PointerIndexError::InvalidArgument, "B1: exact recovery obligations require an absolute stable file path");
}

void fault_tests(Fixture& fixture, const Check& check) {
    const auto meta = snapshot(); const auto data = entries(8); auto b = budgets(); b.chunk_entries = 4;
    const auto file = fixture.file(); require(static_cast<bool>(build(fixture, file, meta, entries()).status));
    const auto prior = read_file(file);
    auto faults = std::make_shared<FaultOps>(); const auto ops = FaultOps::table(faults);
    auto baseline = build(fixture, fixture.file(), meta, data, b, {}, ops); require(static_cast<bool>(baseline.status));
    const auto counts = faults->calls;
    for (Op op : {Op::Open, Op::Size, Op::Write, Op::Read, Op::Resize, Op::Flush, Op::Close, Op::Rename}) {
        const size_t count = counts[static_cast<size_t>(op)];
        for (size_t nth = 1; nth <= count; ++nth) {
            faults->reset(); faults->arm(op, nth);
            auto result = build(fixture, file, meta, data, b, {}, ops);
            check(result.status.outcome == PointerIndexOutcome::Error && !result.published && read_file(file) == prior &&
                  !result.recovery.pending() && !result.counters.open_handles && !result.counters.temporary_files,
                  "B1: each actual Nth open/size/write/read/resize/flush/close/rename failure preserves prior final and retires exact resources");
        }
    }
    for (Op op : {Op::Write, Op::Read}) {
        for (Fault fault : {Fault::ShortTrue, Fault::PartialFalse}) {
            for (size_t nth = 1; nth <= counts[static_cast<size_t>(op)]; ++nth) {
                faults->reset(); faults->arm(op, nth, fault);
                auto result = build(fixture, file, meta, data, b, {}, ops);
                check(result.status.outcome == PointerIndexOutcome::Error && !result.published && read_file(file) == prior && !result.recovery.pending(),
                      "B1: every actual short/partial read/write is refused, not silently completed");
            }
        }
    }
    for (size_t nth = 1; nth <= counts[static_cast<size_t>(Op::Read)]; ++nth) {
        faults->reset(); faults->arm(Op::Read, nth, Fault::Corrupt);
        auto result = build(fixture, file, meta, data, b, {}, ops);
        check(result.status.outcome == PointerIndexOutcome::Error && !result.published && read_file(file) == prior && !result.recovery.pending(),
              "B1: every actual corrupted read, including interleaved merge input, is detected before publication");
    }
    faults->reset(); faults->arm(Op::Open, 5, Fault::AcquiredHandle);
    auto failed_open = build(fixture, file, meta, data, b, {}, ops);
    check(!failed_open.status && !failed_open.counters.open_handles && !failed_open.counters.temporary_files,
          "B1: a failed open that reports an acquired real handle is tracked and cleaned");
    faults->reset(); faults->arm(Op::Read, 2, Fault::Corrupt);
    auto changed = build(fixture, file, meta, data, b, {}, ops);
    check(changed.status.error == PointerIndexError::ChecksumMismatch && !changed.published && read_file(file) == prior,
          "B1: work-file checksum detects read corruption before deriving final output");
    faults->reset(); auto opened = open_pointer_index(file, b, {}, ops); require(static_cast<bool>(opened.status));
    const size_t open_reads = faults->calls[static_cast<size_t>(Op::Read)]; opened.index.close();
    for (size_t nth = 1; nth <= open_reads; ++nth) {
        for (Fault fault : {Fault::Fail, Fault::ShortTrue}) {
            faults->reset(); faults->arm(Op::Read, nth, fault);
            opened = open_pointer_index(file, b, {}, ops);
            check(!opened.status && !opened.index.is_open() && !opened.recovery.pending() && read_file(file) == prior,
                  "B1: every open header/metadata/entry read is exact and transactional");
        }
    }
    faults->reset(); opened = open_pointer_index(file, b, {}, ops); require(static_cast<bool>(opened.status));
    faults->reset(); std::vector<PointerIndexEntry> output;
    auto found = opened.index.range(0, UINT64_MAX, output); require(static_cast<bool>(found.status));
    const size_t reads = faults->calls[static_cast<size_t>(Op::Read)];
    for (size_t nth = 1; nth <= reads; ++nth) {
        faults->reset(); faults->arm(Op::Read, nth, nth % 2 ? Fault::Fail : Fault::ShortTrue);
        output = {{77, 88}}; const auto before = output;
        found = opened.index.range(0, UINT64_MAX, output);
        check(found.status.outcome == PointerIndexOutcome::Error && !found.output_committed && output == before,
              "B1: every lookup probe/materialization I/O failure preserves caller output");
    }
    faults->clear(); opened.index.close();
    faults->reset(); faults->arm(Op::Close, 1, Fault::Fail, true);
    DWORD handles_before = 0, handles_retained = 0, handles_after = 0;
    require(GetProcessHandleCount(GetCurrentProcess(), &handles_before) != FALSE);
    auto retained = build(fixture, file, meta, data, b, {}, ops);
    require(GetProcessHandleCount(GetCurrentProcess(), &handles_retained) != FALSE);
    check(!retained.status && retained.status.cleanup_pending && retained.recovery.pending() && retained.counters.open_handles > 0 &&
          retained.recovery.info() && read_file(file) == prior && handles_retained - handles_before == retained.counters.open_handles,
          "B1: persistent fallible close retains exact actual handles and marker (OS handle count agrees)");
    check(!retained.recovery.retry() && retained.recovery.pending(), "B1: failed cleanup retry does not discard obligations");
    faults->clear(); const auto retry = retained.recovery.retry();
    require(GetProcessHandleCount(GetCurrentProcess(), &handles_after) != FALSE);
    check(retry && !retained.recovery.pending() && handles_after == handles_before,
          "B1: later successful cleanup retry retires retained handles/files (OS count restored)");
    faults->reset(); opened = open_pointer_index(file, b, {}, ops); require(static_cast<bool>(opened.status));
    faults->reset(); faults->arm(Op::Close, 1, Fault::Fail, true);
    auto close = opened.index.close();
    check(close.cleanup_pending && !opened.index.is_open() && !opened.index.close(), "B1: reader close failure stays retryable and prevents new lookup");
    faults->clear(); check(opened.index.close() && read_file(file) == prior, "B1: reader close retry never owns/deletes final path");
    faults->reset(); faults->arm(Op::Remove, counts[static_cast<size_t>(Op::Remove)], Fault::Fail, true);
    auto post_commit = build(fixture, file, meta, data, b, {}, ops);
    check(post_commit.published && post_commit.status.cleanup_pending && post_commit.status.outcome == PointerIndexOutcome::Error &&
          post_commit.recovery.pending() && post_commit.counters.temporary_files == 1 && post_commit.counters.open_handles == 0,
          "B1: post-rename marker deletion debt reports published=true, never false completion");
    faults->clear(); check(static_cast<bool>(post_commit.recovery.retry()), "B1: committed marker cleanup retries without touching new final");
    const auto committed = read_file(file);
    auto pinned = open_pointer_index(file, b); require(static_cast<bool>(pinned.status));
    auto blocked = build(fixture, file, meta, entries(), b);
    check(!blocked.status && !blocked.published, "B1: held immutable reader denies final replacement until explicit close");
    pinned.index.close(); check(read_file(file) == committed, "B1: denied native rename leaves prior complete bytes intact");

    faults->reset(); faults->arm(Op::Close, 1, Fault::Fail, true);
    { auto debt = build(fixture, file, meta, data, b, {}, ops); check(debt.recovery.pending(), "B1: destructor retention fixture acquired debt"); }
    PointerIndexCounters remaining;
    check(!retry_pointer_index_orphans(remaining) && remaining.open_handles > 0 && remaining.temporary_files > 0,
          "B1: destruction retains retryable actual ownership in allocation-free orphan list");
    faults->clear(); check(retry_pointer_index_orphans(remaining) && !remaining.open_handles && !remaining.temporary_files,
          "B1: orphan retries clean actual handles and files, not a model ledger");
    std::weak_ptr<FaultOps> weak;
    {
        auto ephemeral = std::make_shared<FaultOps>(); weak = ephemeral;
        ephemeral->arm(Op::Close, 1, Fault::Fail, true);
        auto debt = build(fixture, file, meta, data, b, {}, FaultOps::table(ephemeral));
        check(debt.recovery.pending(), "B1: callback-context lifetime fixture acquired actual debt");
    }
    auto held = weak.lock(); check(held != nullptr, "B1: orphan ownership retains the immutable operation table's callback context");
    require(held != nullptr); held->clear(); held.reset();
    check(retry_pointer_index_orphans(remaining) && weak.expired(), "B1: successful orphan retry retires callback context after exact cleanup");
}

void recovery_aslr_tests(Fixture& fixture, const Check& check) {
    const auto file = fixture.file(); const auto meta = snapshot(); const auto data = entries();
    require(static_cast<bool>(build(fixture, file, meta, data).status)); const auto prior = read_file(file);
    auto faults = std::make_shared<FaultOps>(); const auto ops = FaultOps::table(faults);
    auto token = fixture.token(file); Stream stream{data}; Cancel cancel; cancel.phase = PointerIndexPhase::Publish; cancel.arm_remove = faults.get();
    auto interrupted = build_pointer_index(token, meta, stream.producer(), budgets(), cancel.cancellation(), ops);
    check(interrupted.status.outcome == PointerIndexOutcome::Cancelled && interrupted.recovery.pending() && !interrupted.published &&
          interrupted.recovery.info()->marker_valid && interrupted.phase == PointerIndexPhase::Publish &&
          exists(fixture.sibling(token, L".stage")) && exists(fixture.sibling(token, L".pending")) && read_file(file) == prior,
          "B1: interruption retains explicit ready-stage metadata and prior final");
    auto recovered = recover_pointer_index(token);
    check(recovered.status && recovered.publication_uncertain && recovered.phase == PointerIndexPhase::Publish && !recovered.published &&
          !recovered.recovery.pending() && !exists(fixture.sibling(token, L".stage")) && read_file(file) == prior,
          "B1: restart recovery cleans even complete staged output; never auto-promotes");
    faults->clear(); check(static_cast<bool>(interrupted.recovery.retry()), "B1: original retry reconciles already-recovered exact paths");

    faults->reset(); token = fixture.token(file); stream.offset = stream.calls = 0;
    faults->arm(Op::Write, 1, Fault::ShortTrue);
    faults->hold_removes = true;
    interrupted = build_pointer_index(token, meta, stream.producer(), budgets(), {}, ops);
    check(interrupted.status.error == PointerIndexError::ShortIo && interrupted.recovery.pending() &&
          !interrupted.recovery.counters().disk_bytes_exact && read_file(file) == prior,
          "B1: true short journal write retains explicit conservative partial extent on failed delete");
    recovered = recover_pointer_index(token);
    check(recovered.status && recovered.recovered_partial && !recovered.published && read_file(file) == prior,
          "B1: truncated journal is partial recovery metadata, never a complete index");
    faults->clear(); check(static_cast<bool>(interrupted.recovery.retry()), "B1: torn-marker ownership retires after actual recovery");

    for (uint64_t i = 1; i <= 12; ++i) {
        auto current = snapshot(meta.modules[0].base + i * 0x10000000ull); current.pid += static_cast<uint32_t>(i);
        current.session += i; current.generation += i;
        PointerIndexRoot root{0, 0x1000}; uint64_t slot = 99;
        auto rebased = rebase_pointer_index_root(meta, root, current, slot);
        const std::vector<PointerIndexEntry> roots{{0x6000, current.modules[0].base + root.rva}};
        const auto aslr_file = fixture.file(); auto built = build(fixture, aslr_file, current, roots);
        auto opened = open_pointer_index(aslr_file); PointerIndexRoot resolved;
        check(rebased && slot == current.modules[0].base + root.rva && built.status && opened.status &&
              opened.index.root_for_slot(slot, resolved) && resolved == root && *opened.index.snapshot() == current,
              "B1: repeated ASLR sessions preserve checked module-relative recipe, not stale absolute slots");
        opened.index.close();
        current.modules[0].build.hash[0] ^= 1; slot = 99;
        check(!rebase_pointer_index_root(meta, root, current, slot) && slot == 99,
              "B1: changed checked build refuses stale recipe transactionally");
    }
    auto current = meta; current.modules[0].path = "C:/other/fixture.exe"; uint64_t slot = 99;
    check(!rebase_pointer_index_root(meta, {0, 0x1000}, current, slot) && slot == 99, "B1: basename alone never matches ASLR recipe");
    current = meta; current.modules[0].root_rvas.clear();
    check(!rebase_pointer_index_root(meta, {0, 0x1000}, current, slot), "B1: current root metadata must declare recipe slot");
    check(!rebase_pointer_index_root(meta, {99, 0x1000}, meta, slot), "B1: corrupt recipe module ordinal refused");
}

#ifdef HX_POINTER_INDEX_TEST_MAIN
constexpr DWORD kCrashExit = 177;
struct Crash {
    PointerIndexPhase phase;
    static bool requested(void* p, PointerIndexPhase phase, const PointerIndexCounters& counters) noexcept {
        const auto wanted = static_cast<Crash*>(p)->phase;
        if (phase != wanted) return false;
        if (phase == PointerIndexPhase::Collect && !counters.sorted_runs) return false;
        if (phase == PointerIndexPhase::Sort && !counters.comparisons) return false;
        if (phase == PointerIndexPhase::Merge && !counters.merge_passes) return false;
        // No C++ owner destructors: kernel process teardown closes native handles
        // while the already-flushed journal and partial siblings survive.
        ExitProcess(kCrashExit);
    }
};
int crash_worker(const wchar_t* file, uint64_t transaction, uint32_t phase) {
    auto b = budgets(); auto meta = snapshot(); ++meta.session; ++meta.generation;
    const auto data = entries(phase == static_cast<uint32_t>(PointerIndexPhase::Sort) ? 200 : 53);
    if (phase == static_cast<uint32_t>(PointerIndexPhase::Sort)) b.chunk_entries = 256;
    Stream stream{data}; auto ops = PointerIndexFileOps::win32();
    Crash crash{static_cast<PointerIndexPhase>(phase)};
    PointerIndexCancellation cancel;
    if (phase) cancel = {&crash, Crash::requested};
    else {
        ops.replace = [](void*, const wchar_t* stage, const wchar_t* final, uint32_t& e) noexcept {
            const auto native = PointerIndexFileOps::win32();
            if (!native.replace(nullptr, stage, final, e)) return false;
            ExitProcess(kCrashExit); // Atomic commit completed, marker not deleted.
        };
    }
    (void)build_pointer_index({file, transaction}, meta, stream.producer(), b, cancel, ops);
    return 2;
}
void crash_tests(Fixture& fixture, const Check& check) {
    std::array<wchar_t, 32768> executable{};
    const DWORD n = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    require(n && n < executable.size());
    const auto file = fixture.file(); require(static_cast<bool>(build(fixture, file, snapshot(), entries()).status));
    auto prior = read_file(file);
    for (uint32_t phase : {1u, 2u, 3u, 4u, 5u, 0u}) {
        const auto token = fixture.token(file);
        std::wstring command = L"\"" + std::wstring(executable.data()) + L"\" --b1-crash \"" + file + L"\" " +
                               std::to_wstring(token.transaction) + L" " + std::to_wstring(phase);
        STARTUPINFOW start{}; start.cb = sizeof(start); PROCESS_INFORMATION child{};
        require(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &child) != FALSE);
        const DWORD waited = WaitForSingleObject(child.hProcess, 30000);
        if (waited != WAIT_OBJECT_0) { TerminateProcess(child.hProcess, 2); WaitForSingleObject(child.hProcess, 30000); }
        DWORD exited = 0; const bool exit_read = GetExitCodeProcess(child.hProcess, &exited) != FALSE;
        const bool thread_closed = CloseHandle(child.hThread) != FALSE, process_closed = CloseHandle(child.hProcess) != FALSE;
        require(waited == WAIT_OBJECT_0 && exit_read && thread_closed && process_closed && exited == kCrashExit);
        const auto after = read_file(file);
        check(exists(fixture.sibling(token, L".pending")) && (phase ? after == prior : after != prior),
              "B1: actual child process interruption preserves prior bytes until the exact native rename commit");
        auto recovered = recover_pointer_index(token);
        check(recovered.status && !recovered.published && !recovered.recovery.pending() && read_file(file) == after &&
              !exists(fixture.sibling(token, L".pending")) && !exists(fixture.sibling(token, L".stage")),
              "B1: actual process-crash recovery only retires exact siblings, never promotes or rolls back a committed final");
        prior = after;
    }
}
#endif
} // namespace

void test_pointer_index(const Check& check) {
    Fixture fixture;
    normal_tests(fixture, check);
    malformed_tests(fixture, check);
    budget_cancel_tests(fixture, check);
    fault_tests(fixture, check);
    recovery_aslr_tests(fixture, check);
#ifdef HX_POINTER_INDEX_TEST_MAIN
    crash_tests(fixture, check);
#endif
    PointerIndexCounters remaining;
    check(retry_pointer_index_orphans(remaining) && !remaining.open_handles && !remaining.temporary_files,
          "B1: test completion has no hidden native cleanup debt");
}

#ifdef HX_POINTER_INDEX_TEST_MAIN
int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && std::wcscmp(argv[1], L"--b1-crash") == 0) {
        const uint64_t transaction = std::wcstoull(argv[3], nullptr, 10);
        const auto phase = static_cast<uint32_t>(std::wcstoul(argv[4], nullptr, 10));
        return transaction && phase <= 5 ? crash_worker(argv[2], transaction, phase) : 2;
    }
    unsigned passed = 0, failed = 0;
    try {
        test_pointer_index([&](bool result, const std::string& name) {
            if (result) ++passed;
            else { ++failed; std::fprintf(stderr, "FAIL: %s\n", name.c_str()); }
        });
    } catch (const std::exception& e) { ++failed; std::fprintf(stderr, "EXCEPTION: %s\n", e.what()); }
    std::printf("pointer-index: %u passed, %u failed\n", passed, failed);
    return failed ? 1 : 0;
}
#endif
