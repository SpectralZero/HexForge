#include "test_patch_admission.hpp"
#include "../tool/patch_admission.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace {

using Check = std::function<void(bool, const std::string&)>;
using Code = hx::PatchAdmissionCode;
using ByteState = hx::PatchAdmissionByteState;
using CaveRequirement = hx::PatchAdmissionCaveRequirement;
constexpr uintptr_t kBase = 0x140000000;
constexpr uint32_t kImageSize = 0x5000;
constexpr uint32_t kNt = 0x80;
constexpr uint32_t kOptional = kNt + 24;
constexpr uint32_t kSections = kOptional + 240;
constexpr uint32_t kHeaders = 0x400;
constexpr uint32_t kFunction = 0x1010;
constexpr uint32_t kPdata = 0x3000;
constexpr uint32_t kUnwind = 0x4000;
constexpr size_t kPage = 0x1000;
constexpr uint32_t kPID = 7351;
constexpr uint64_t kSession = 0x0123456789abcdef;
constexpr uint32_t kCommit = 0x1000;
constexpr uint32_t kReserve = 0x2000;
constexpr uint32_t kImage = 0x1000000;
constexpr uint32_t kPrivate = 0x20000;
constexpr uint32_t kCodeFlags = 0x60000020;
constexpr uint32_t kDataFlags = 0x40000040;

void put16(std::vector<uint8_t>& bytes, size_t offset, uint16_t value) {
    for (size_t i = 0; i < 2; ++i) bytes.at(offset + i) = static_cast<uint8_t>(value >> (i * 8));
}

void put32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    for (size_t i = 0; i < 4; ++i) bytes.at(offset + i) = static_cast<uint8_t>(value >> (i * 8));
}

void put64(std::vector<uint8_t>& bytes, size_t offset, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) bytes.at(offset + i) = static_cast<uint8_t>(value >> (i * 8));
}

std::array<uint8_t, 5> mov(uint32_t immediate) {
    return {0xb8, static_cast<uint8_t>(immediate), static_cast<uint8_t>(immediate >> 8),
            static_cast<uint8_t>(immediate >> 16), static_cast<uint8_t>(immediate >> 24)};
}

std::array<uint8_t, 5> jump(uintptr_t destination) {
    const int64_t displacement = static_cast<int64_t>(destination) - static_cast<int64_t>(kBase + kFunction + 5);
    const uint32_t raw = static_cast<uint32_t>(displacement);
    return {0xe9, static_cast<uint8_t>(raw), static_cast<uint8_t>(raw >> 8),
            static_cast<uint8_t>(raw >> 16), static_cast<uint8_t>(raw >> 24)};
}

std::array<uint8_t, 5> jump_from(uintptr_t origin, uintptr_t destination) {
    const int64_t displacement = static_cast<int64_t>(destination) - static_cast<int64_t>(origin + 5);
    const uint32_t raw = static_cast<uint32_t>(displacement);
    return {0xe9, static_cast<uint8_t>(raw), static_cast<uint8_t>(raw >> 8),
            static_cast<uint8_t>(raw >> 16), static_cast<uint8_t>(raw >> 24)};
}

std::vector<uint8_t> pe_image() {
    std::vector<uint8_t> bytes(kImageSize, 0);
    put16(bytes, 0, 0x5a4d);
    put32(bytes, 60, kNt);
    put32(bytes, kNt, 0x4550);
    put16(bytes, kNt + 4, 0x8664);
    put16(bytes, kNt + 6, 4);
    put32(bytes, kNt + 8, 0x65010203);
    put16(bytes, kNt + 20, 240);
    put16(bytes, kNt + 22, 0x22);
    put16(bytes, kOptional, 0x20b);
    put32(bytes, kOptional + 16, 0x1000);
    put64(bytes, kOptional + 24, kBase);
    put32(bytes, kOptional + 32, kPage);
    put32(bytes, kOptional + 36, 0x200);
    put32(bytes, kOptional + 56, kImageSize);
    put32(bytes, kOptional + 60, kHeaders);
    put32(bytes, kOptional + 64, 0x8badf00d);
    put32(bytes, kOptional + 108, 16);
    put32(bytes, kOptional + 112 + 3 * 8, kPdata);
    put32(bytes, kOptional + 116 + 3 * 8, 36);
    const std::array<const char*, 4> names{".text", ".rdata", ".pdata", ".xdata"};
    for (size_t i = 0; i < 4; ++i) {
        const size_t offset = kSections + i * 40;
        std::memcpy(bytes.data() + offset, names[i], std::strlen(names[i]));
        put32(bytes, offset + 8, 0x200);
        put32(bytes, offset + 12, static_cast<uint32_t>((i + 1) * kPage));
        put32(bytes, offset + 16, 0x200);
        put32(bytes, offset + 20, static_cast<uint32_t>(kHeaders + i * 0x200));
        put32(bytes, offset + 36, i ? kDataFlags : kCodeFlags);
    }
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t begin = 0x1000 + i * 0x10;
        const auto instruction = mov(i + 1);
        std::copy(instruction.begin(), instruction.end(), bytes.begin() + begin);
        bytes[begin + 5] = 0xc3;
        put32(bytes, kPdata + i * 12, begin);
        put32(bytes, kPdata + i * 12 + 4, begin + 6);
        put32(bytes, kPdata + i * 12 + 8, kUnwind);
    }
    bytes[kUnwind] = 1;
    return bytes;
}

enum class Transfer { FalseNone, TrueShort, FalseShort, FalseFull, TrueZero, TrueOver };
enum class Drift { None, Body, Ret, Headers, Pdata, Unwind, Mapping, PID, Session, Exit, Module,
                   CaveMapping, CaveOwnership };

// Loaded-image/fault seam: it exposes only read/query/identity/ownership calls.
// Scenario setup (and explicit simulated external drift) changes the model, not
// the verifier. No target write/protect/flush/allocate/free API exists here.
struct ReadOnlyImage : std::enable_shared_from_this<ReadOnlyImage> {
    hx::PatchAdmissionSession identity{kPID, kSession, true, hx::PatchAdmissionArchitecture::X64};
    std::vector<uint8_t> bytes = pe_image();
    std::vector<hx::PatchAdmissionModule> modules{{kBase, kImageSize}};
    std::vector<hx::PatchAdmissionMapping> mappings;
    hx::PatchAdmissionCave ownedCave{kBase + 0x10000, kPage};
    bool caveOwned = true;
    bool caveUnpublished = true;
    bool caveRetainedImmutable = true;
    bool moduleFailure = false;
    bool moduleThrow = false;
    bool moduleBadAlloc = false;
    size_t failModules = 0;
    size_t failCave = 0;
    size_t failRead = 0;
    size_t failQuery = 0;
    size_t failSession = 0;
    size_t readCalls = 0;
    size_t queryCalls = 0;
    size_t sessionCalls = 0;
    size_t moduleCalls = 0;
    size_t caveCalls = 0;
    size_t moduleCap = 0;
    size_t queryChunk = 0;
    size_t driftRead = 0;
    Drift drift = Drift::None;
    Transfer transfer = Transfer::FalseNone;
    CaveRequirement lastCaveRequirement = CaveRequirement::OwnedUnpublished;

    ReadOnlyImage() {
        for (size_t i = 0; i < kImageSize / kPage; ++i)
            mappings.push_back({kBase + i * kPage, kPage, kBase, 0x80,
                                i == 1 ? 0x20u : 0x02u, kCommit, kImage});
        mappings.push_back({ownedCave.address, ownedCave.span, ownedCave.address, 0x40, 0x40, kCommit, kPrivate});
    }

    hx::PatchAdmissionSource source() {
        return {shared_from_this(), session, enumerate, query, read, validate_cave};
    }

    hx::PatchAdmissionStoppedView stopped() {
        return {shared_from_this(), identity.pid, identity.id, true,
                {{7352, kBase + kFunction, true}, {7353, kBase + kFunction + 5, true},
                 {7354, kBase + 0x1020, true}}};
    }

    void reset_calls() {
        readCalls = queryCalls = sessionCalls = moduleCalls = caveCalls = 0;
    }

    void set_cave(uintptr_t address, size_t span = kPage) {
        ownedCave = {address, span};
        mappings.back() = {address, span, address, 0x40, 0x40, kCommit, kPrivate};
    }

    void put_body(const std::vector<uint8_t>& body) {
        std::copy(body.begin(), body.end(), bytes.begin() + kFunction);
    }
    // Accept a fixed array too (older call sites and the six-byte fixtures).
    void put_body(const std::array<uint8_t, 6>& body) {
        std::copy(body.begin(), body.end(), bytes.begin() + kFunction);
    }

    void external_drift() noexcept {
        switch (drift) {
        case Drift::Body: bytes[kFunction + 1] ^= 0x40; break;
        case Drift::Ret: bytes[kFunction + 5] ^= 1; break;
        case Drift::Headers: bytes[kNt + 8] ^= 1; break;
        case Drift::Pdata: bytes[kPdata] ^= 1; break;
        case Drift::Unwind: bytes[kUnwind + 1] = 1; break;
        case Drift::Mapping: mappings[1].protection = 0x40; break;
        case Drift::PID: ++identity.pid; break;
        case Drift::Session: ++identity.id; break;
        case Drift::Exit: identity.running = false; break;
        case Drift::Module: modules[0].size -= kPage; break;
        case Drift::CaveMapping: mappings.back().protection = 0x20; break;
        case Drift::CaveOwnership: caveUnpublished = false; break;
        default: break;
        }
    }

    static bool session(void* context, hx::PatchAdmissionSession& output) noexcept {
        auto& image = *static_cast<ReadOnlyImage*>(context);
        if (++image.sessionCalls == image.failSession) return false;
        output = image.identity;
        return true;
    }

    static bool enumerate(void* context, size_t cap, std::vector<hx::PatchAdmissionModule>& output) {
        auto& image = *static_cast<ReadOnlyImage*>(context);
        const size_t call = ++image.moduleCalls;
        image.moduleCap = cap;
        if (image.moduleBadAlloc) throw std::bad_alloc();
        if (image.moduleThrow) throw std::runtime_error("module read model fault");
        if (image.moduleFailure || call == image.failModules) return false;
        // Over-cap scenario deliberately violates the callback contract, proving
        // the consumer also refuses rather than trusting a successful callback.
        output = image.modules;
        return true;
    }

    static bool query(void* context, uintptr_t address, hx::PatchAdmissionMapping& output) noexcept {
        auto& image = *static_cast<ReadOnlyImage*>(context);
        if (++image.queryCalls == image.failQuery) return false;
        for (const auto& mapping : image.mappings) {
            if (address < mapping.base || address - mapping.base >= mapping.size) continue;
            output = mapping;
            if (image.queryChunk && address >= kBase && address - kBase < kImageSize) {
                output.base = address;
                output.size = (std::min)(image.queryChunk, size_t{kImageSize} - (address - kBase));
            }
            return true;
        }
        return false;
    }

    static bool read(void* context, uintptr_t address, void* output, size_t size, size_t& got) noexcept {
        auto& image = *static_cast<ReadOnlyImage*>(context);
        const size_t call = ++image.readCalls;
        got = 0;
        if (!output || address < kBase || address - kBase > image.bytes.size() ||
            size > image.bytes.size() - (address - kBase)) return false;
        bool result = true;
        size_t copy = size;
        if (call == image.failRead) {
            switch (image.transfer) {
            case Transfer::FalseNone: copy = 0; result = false; break;
            case Transfer::TrueShort: copy = size - 1; break;
            case Transfer::FalseShort: copy = size - 1; result = false; break;
            case Transfer::FalseFull: result = false; break;
            case Transfer::TrueZero: copy = 0; break;
            case Transfer::TrueOver: break;
            }
        }
        if (copy) std::memcpy(output, image.bytes.data() + (address - kBase), copy);
        got = call == image.failRead && image.transfer == Transfer::TrueOver ? size + 1 : copy;
        if (call == image.driftRead) image.external_drift();
        return result;
    }

    static bool validate_cave(void* context, const hx::PatchAdmissionSession& session,
                              const hx::PatchAdmissionCave& cave, CaveRequirement requirement) noexcept {
        auto& image = *static_cast<ReadOnlyImage*>(context);
        const size_t call = ++image.caveCalls;
        image.lastCaveRequirement = requirement;
        return call != image.failCave && image.caveOwned && image.ownedCave == cave && session == image.identity &&
               (requirement == CaveRequirement::OwnedUnpublished ? image.caveUnpublished : image.caveRetainedImmutable);
    }
};

hx::PatchAdmissionResult admit_mov(const std::shared_ptr<ReadOnlyImage>& image) {
    const auto replacement = mov(27);
    return hx::admit_patch(image->source(), {kBase + kFunction, replacement, {}});
}

void expect_refusal(const Check& check, const std::string& label, const std::shared_ptr<ReadOnlyImage>& image,
                    const hx::PatchAdmissionRequest& request, Code expected = Code::Accepted) {
    const auto bytes = image->bytes;
    const auto maps = image->mappings;
    const auto modules = image->modules;
    const auto result = hx::admit_patch(image->source(), request);
    check(!result && !result.certificate && result.status.reason_text()[0] && !static_cast<bool>(result.status) &&
          (expected == Code::Accepted || result.status.code == expected) && image->bytes == bytes &&
          image->mappings == maps && image->modules == modules, "admission: " + label);
}

void pure_body_tests(const Check& check) {
    static_assert(!std::is_default_constructible_v<hx::PatchAdmissionCertificate>);
    static_assert(std::is_same_v<decltype(std::declval<const hx::PatchAdmissionCertificate&>().data()),
                                 const hx::PatchAdmissionCertificateData&>);
    for (const uint32_t immediate : {0u, 1u, 0x7fffffffu, 0x80000000u, 0xffffffffu, 0xc3b890e9u}) {
        const auto instruction = mov(immediate);
        std::array<uint8_t, 6> body{};
        std::copy(instruction.begin(), instruction.end(), body.begin());
        body[5] = 0xc3;
        hx::PatchAdmissionBoundaries boundaries{{99, 77, 55}};
        const auto status = hx::verify_patch_admission_body(body, boundaries);
        check(static_cast<bool>(status) && boundaries.offsets == std::vector<uint32_t>{0, 5, 6},
              "admission pure: independent full decode; immediate bytes never create boundaries");
    }
    // Bodies that must still be refused: empty, truncated, no terminal ret,
    // relative branch/call, jcc, and RIP-relative (position-dependent).
    const std::vector<std::vector<uint8_t>> unsupported{
        {}, {0xb8}, {0xb8, 1, 0, 0, 0}, {0xb8, 1, 0, 0, 0, 0xc3, 0x90},
        {0xe9, 1, 0, 0, 0, 0xc3}, {0xe8, 1, 0, 0, 0, 0xc3}, {0x75, 1, 0x90, 0x90, 0x90, 0xc3},
        {0x48, 0xb8, 1, 0, 0, 0, 0xc3}, {0xb8, 1, 0, 0, 0, 0xc2},
        {0xff, 0x25, 0, 0, 0, 0}
    };
    for (const auto& body : unsupported) {
        hx::PatchAdmissionBoundaries boundaries{{99, 77, 55}};
        const auto original = boundaries;
        const auto status = hx::verify_patch_admission_body(body, boundaries);
        check(!status && status.code == Code::UnsupportedBody && boundaries == original,
              "admission pure: unsupported ISA/control flow/truncation leaves boundaries unchanged");
    }
    // Bodies the widened grammar now admits on purpose: any whole-instruction leaf
    // that ends in ret, has no branch/call and no RIP-relative operand. Replacing
    // the whole function with a jump is mechanically safe whatever the leaf does,
    // because undo restores the exact bytes and the thread-RIP check uses the real
    // decoded boundaries. This is the surface that lets a 14-byte absolute entry
    // be certified over a longer leaf.
    const std::vector<std::vector<uint8_t>> supported{
        {0x90, 0x90, 0x90, 0x90, 0x90, 0xc3},
        {0xb9, 1, 0, 0, 0, 0xc3},
        {0xc3, 0x90, 0x90, 0x90, 0x90, 0xc3},
    };
    for (const auto& body : supported) {
        hx::PatchAdmissionBoundaries boundaries;
        const auto status = hx::verify_patch_admission_body(body, boundaries);
        check(static_cast<bool>(status) && boundaries.offsets.front() == 0 &&
                  boundaries.offsets.back() == body.size(),
              "admission pure: a whole-instruction leaf ending in ret is admitted");
    }
    // A 14-byte leaf (mov rax,imm64; ret is 11, so use nop pad + ret) is admitted and
    // its boundaries are every real instruction start, which is what a 14-byte
    // absolute entry needs.
    {
        std::vector<uint8_t> fourteen(14, 0x90);
        fourteen[13] = 0xc3;
        hx::PatchAdmissionBoundaries b;
        const auto status = hx::verify_patch_admission_body(fourteen, b);
        check(static_cast<bool>(status) && b.offsets.size() == 15 && b.offsets.back() == 14,
              "admission pure: a fourteen-byte leaf is admitted with per-instruction boundaries");
    }
}

void certificate_tests(const Check& check) {
    auto image = std::make_shared<ReadOnlyImage>();
    const auto bytes = image->bytes;
    const auto maps = image->mappings;
    const auto result = admit_mov(image);
    check(static_cast<bool>(result) && image->bytes == bytes && image->mappings == maps &&
          image->moduleCap == hx::patch_admission_limits::max_modules && image->caveCalls == 0,
          "admission image: ordinary six-byte pdata leaf is independently admitted read-only");
    if (!result) return;
    const auto& certificate = *result.certificate;
    const auto& data = certificate.data();
    const auto old = mov(2);
    const auto installed = mov(27);
    check(data.session.pid == kPID && data.session.id == kSession && data.pe.module.base == kBase &&
          data.pe.module.size == kImageSize && data.pe.machine == 0x8664 && data.pe.sizeOfImage == kImageSize &&
          data.pe.timeDateStamp == 0x65010203 && data.pe.checksum == 0x8badf00d &&
          data.pe.sizeOfHeaders == kHeaders && data.pe.ntHeaderOffset == kNt &&
          data.pe.sectionTableOffset == kSections && data.pe.sectionCount == 4 &&
          data.pe.pdataRva == kPdata && data.pe.pdataSize == 36,
          "admission image: certificate pins PID/session and checked AMD64 PE identity");
    check(data.functionIdentity.beginRva == kFunction && data.functionIdentity.endRva == kFunction + 6 &&
          data.functionIdentity.unwindRva == kUnwind && data.functionIdentity.pdataEntryIndex == 1 &&
          data.functionIdentity.codeSectionIndex == 0 && data.functionIdentity.pdataSectionIndex == 2 &&
          data.functionIdentity.unwindSectionIndex == 3 && data.function.address == kBase + kFunction &&
          data.function.size == 6 && data.patch.address == data.function.address && data.patch.size == 5,
          "admission image: entire function and exact patch span have independent pdata/section provenance");
    check(data.headers == std::vector<uint8_t>(bytes.begin(), bytes.begin() + kHeaders) &&
          data.pdata == std::vector<uint8_t>(bytes.begin() + kPdata, bytes.begin() + kPdata + 36) &&
          data.leafUnwind == std::array<uint8_t, 4>{1, 0, 0, 0} && data.imageMappings.size() == 5 &&
          data.caveMappings.empty() && data.cave.address == 0 && data.cave.span == 0,
          "admission image: exact headers/sections/complete pdata/unwind and mappings are retained");
    check(std::equal(old.begin(), old.end(), data.originalBody.begin()) &&
          std::equal(installed.begin(), installed.end(), data.installedBody.begin()) &&
          data.originalBody[5] == 0xc3 && data.installedBody[5] == 0xc3 &&
          data.originalBoundaries.offsets == std::vector<uint32_t>{0, 5, 6} &&
          data.installedBoundaries == data.originalBoundaries,
          "admission image: exact original/installed instructions preserve ret and both boundary sets");
    auto stopped = image->stopped();
    check(static_cast<bool>(hx::recheck_patch_admission(certificate, stopped, ByteState::Original)) && image->bytes == bytes,
          "admission stopped: exact Original-state pre-apply recheck is read-only");
    check(hx::recheck_patch_admission(certificate, stopped, ByteState::Installed).code == Code::ChangedBytes,
          "admission stopped: Installed expectation cannot accept original bytes");
    image->put_body(data.installedBody); // Simulated coordinator publication, outside the verifier.
    const auto installedBytes = image->bytes;
    check(static_cast<bool>(hx::recheck_patch_admission(certificate, stopped, ByteState::Installed)) &&
          image->bytes == installedBytes && image->mappings == maps,
          "admission stopped: exact Installed-state pre-undo recheck is read-only");
    check(hx::recheck_patch_admission(certificate, stopped, ByteState::Original).code == Code::ChangedBytes,
          "admission stopped: Original expectation cannot accept installed bytes");
    image->bytes[kFunction + 5] = 0x90;
    check(hx::recheck_patch_admission(certificate, stopped, ByteState::Installed).code == Code::ChangedBytes,
          "admission stopped: unchanged ret continuation is part of the exact expected state");

    auto retained = std::make_shared<ReadOnlyImage>();
    std::weak_ptr<ReadOnlyImage> weak = retained;
    auto heldResult = admit_mov(retained);
    retained.reset();
    check(heldResult && !weak.expired(), "admission lifetime: immutable certificate retains exact read-only session owner");
    heldResult.certificate.reset();
    check(weak.expired(), "admission lifetime: dropping the certificate releases only its pin, never a target resource operation");

    for (uint32_t pid : {1u, 4u, 0xffffffffu}) {
        auto ordinary = std::make_shared<ReadOnlyImage>();
        ordinary->identity.pid = pid;
        check(static_cast<bool>(admit_mov(ordinary)), "admission identity: no PID or fixture-name exemption is needed or consulted");
    }

    auto unused = std::make_shared<ReadOnlyImage>();
    unused->mappings[2].state = kReserve;
    unused->mappings[2].protection = 0;
    check(static_cast<bool>(admit_mov(unused)), "admission image: unused reserved image pages do not substitute for used metadata/code mappings");
}

void unsupported_origin_and_patch_tests(const Check& check) {
    const auto replacement = mov(27);
    for (size_t offset = 1; offset < 6; ++offset) {
        auto image = std::make_shared<ReadOnlyImage>();
        expect_refusal(check, "mid-instruction/ret origins are not pdata function origins", image,
                       {kBase + kFunction + offset, replacement, {}}, Code::OriginNotFunctionStart);
    }
    for (uintptr_t origin : {uintptr_t{0}, UINTPTR_MAX - 4, uintptr_t{1} << 47}) {
        auto image = std::make_shared<ReadOnlyImage>();
        expect_refusal(check, "invalid/canonical-overflow origin refuses before metadata reads", image,
                       {origin, replacement, {}}, Code::InvalidRequest);
        check(image->readCalls == 0 && image->queryCalls == 0, "admission bounds: invalid origin performs no reads/queries");
    }
    const std::vector<std::vector<uint8_t>> patches{
        {}, {0x90}, {0xb8, 1, 0, 0}, {0xb8, 1, 0, 0, 0, 0xc3},
        {0x90, 0x90, 0x90, 0x90, 0x90}, {0xe8, 0, 0, 0, 0}, {0x48, 0xb8, 1, 0, 0},
        {0xff, 0x25, 0, 0, 0}, {0xff, 0x25, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8}
    };
    for (const auto& patch : patches) {
        auto image = std::make_shared<ReadOnlyImage>();
        expect_refusal(check, "partial/extended/NOP-padding/call/prefix/inline-pointer/far14 patches refuse", image,
                       {kBase + kFunction, patch, {}}, Code::UnsupportedPatch);
    }
    auto image = std::make_shared<ReadOnlyImage>();
    expect_refusal(check, "mov cannot carry a stray cave declaration", image,
                   {kBase + kFunction, replacement, image->ownedCave}, Code::InvalidRequest);
    for (const std::array<uint8_t, 6>& body : {
            std::array<uint8_t, 6>{0xe9, 0, 0, 0, 0, 0xc3},
            std::array<uint8_t, 6>{0xe8, 0, 0, 0, 0, 0xc3},
            std::array<uint8_t, 6>{0x48, 0xb8, 1, 0, 0, 0},
            std::array<uint8_t, 6>{0x75, 1, 0x90, 0x90, 0x90, 0xc3}}) {
        image = std::make_shared<ReadOnlyImage>();
        image->put_body(body);
        expect_refusal(check, "pdata alone cannot admit an unsupported original body", image,
                       {kBase + kFunction, replacement, {}}, Code::UnsupportedBody);
    }
    for (uint32_t size : {5u, 7u, 14u, 0x100u}) {
        image = std::make_shared<ReadOnlyImage>();
        put32(image->bytes, kPdata + 12 + 4, kFunction + size);
        // Remove the following entry, so extended functions do not first fail
        // for overlap. The complete body, not request/encoder length, must fail.
        put32(image->bytes, kOptional + 116 + 3 * 8, 24);
        expect_refusal(check, "partial/extended complete function ranges are unsupported", image,
                       {kBase + kFunction, replacement, {}}, Code::UnsupportedBody);
    }
    image = std::make_shared<ReadOnlyImage>();
    image->modules.clear();
    expect_refusal(check, "ordinary code bytes outside enumerated PE images are not proof", image,
                   {kBase + kFunction, replacement, {}}, Code::MissingModule);
    image = std::make_shared<ReadOnlyImage>();
    for (auto& mapping : image->mappings) if (mapping.type == kImage) mapping.type = kPrivate;
    expect_refusal(check, "private/scratch fake PE headers and mov/ret bytes never admit", image,
                   {kBase + kFunction, replacement, {}}, Code::InvalidMapping);
}

void malformed_image_tests(const Check& check) {
    using Scenario = std::pair<const char*, std::function<void(ReadOnlyImage&)>>;
    const std::vector<Scenario> scenarios{
        {"bad DOS magic", [](auto& image) { image.bytes[0] = 0; }},
        {"negative e_lfanew", [](auto& image) { put32(image.bytes, 60, 0xffffffff); }},
        {"e_lfanew outside header bound", [](auto& image) { put32(image.bytes, 60, 0x10000); }},
        {"unaligned e_lfanew", [](auto& image) { put32(image.bytes, 60, kNt + 1); }},
        {"bad PE signature", [](auto& image) { image.bytes[kNt] = 0; }},
        {"x86 machine", [](auto& image) { put16(image.bytes, kNt + 4, 0x14c); }},
        {"non-executable image", [](auto& image) { put16(image.bytes, kNt + 22, 0x20); }},
        {"short optional header", [](auto& image) { put16(image.bytes, kNt + 20, 232); }},
        {"zero sections", [](auto& image) { put16(image.bytes, kNt + 6, 0); }},
        {"over-limit sections", [](auto& image) { put16(image.bytes, kNt + 6, 97); }},
        {"PE32 optional magic", [](auto& image) { put16(image.bytes, kOptional, 0x10b); }},
        {"oversized directory count", [](auto& image) { put32(image.bytes, kOptional + 108, UINT32_MAX); }},
        {"truncated directory count", [](auto& image) { put32(image.bytes, kOptional + 108, 3); }},
        {"SizeOfImage differs from module", [](auto& image) { put32(image.bytes, kOptional + 56, kImageSize - 1); }},
        {"headers do not cover sections", [](auto& image) { put32(image.bytes, kOptional + 60, 0x200); }},
        {"headers exceed bound", [](auto& image) { put32(image.bytes, kOptional + 60, 0x10001); }},
        {"headers unaligned", [](auto& image) { put32(image.bytes, kOptional + 60, kHeaders + 1); }},
        {"zero section alignment", [](auto& image) { put32(image.bytes, kOptional + 32, 0); }},
        {"unsupported small section alignment", [](auto& image) { put32(image.bytes, kOptional + 32, 0x200); }},
        {"invalid file alignment", [](auto& image) { put32(image.bytes, kOptional + 36, 0x300); }},
        {"preferred image base wraps canonical range", [](auto& image) { put64(image.bytes, kOptional + 24, UINT64_MAX); }},
        {"overlapping virtual sections", [](auto& image) { put32(image.bytes, kSections + 40 + 12, 0x1000); }},
        {"section RVA past image", [](auto& image) { put32(image.bytes, kSections + 12, UINT32_MAX); }},
        {"section extent wraps", [](auto& image) { put32(image.bytes, kSections + 8, UINT32_MAX); }},
        {"zero virtual section size", [](auto& image) { put32(image.bytes, kSections + 8, 0); }},
        {"raw ranges overlap", [](auto& image) { put32(image.bytes, kSections + 40 + 20, kHeaders); }},
        {"raw file range wraps", [](auto& image) { put32(image.bytes, kSections + 20, 0xfffffe00); }},
        {"raw file range in headers", [](auto& image) { put32(image.bytes, kSections + 20, 0x200); }},
        {"raw pointer without raw bytes", [](auto& image) { put32(image.bytes, kSections + 2 * 40 + 16, 0); }},
        {"entrypoint outside code", [](auto& image) { put32(image.bytes, kOptional + 16, 0x2000); }},
        {"directory RVA wraps", [](auto& image) { put32(image.bytes, kOptional + 112, UINT32_MAX); put32(image.bytes, kOptional + 116, 8); }},
        {"half-empty directory", [](auto& image) { put32(image.bytes, kOptional + 112, 0x2000); }},
        {"security file offset wraps", [](auto& image) { put32(image.bytes, kOptional + 112 + 4 * 8, 0xfffffff8); put32(image.bytes, kOptional + 116 + 4 * 8, 16); }},
        {"missing pdata", [](auto& image) { put32(image.bytes, kOptional + 112 + 3 * 8, 0); put32(image.bytes, kOptional + 116 + 3 * 8, 0); }},
        {"unaligned pdata RVA", [](auto& image) { put32(image.bytes, kOptional + 112 + 3 * 8, kPdata + 1); }},
        {"partial pdata entry", [](auto& image) { put32(image.bytes, kOptional + 116 + 3 * 8, 35); }},
        {"pdata outside data section", [](auto& image) { put32(image.bytes, kOptional + 112 + 3 * 8, kFunction); }},
        {"writable pdata section", [](auto& image) { put32(image.bytes, kSections + 2 * 40 + 36, kDataFlags | 0x80000000); }},
        {"executable pdata section", [](auto& image) { put32(image.bytes, kSections + 2 * 40 + 36, kDataFlags | 0x20000000); }},
        {"uninitialized pdata section", [](auto& image) { put32(image.bytes, kSections + 2 * 40 + 36, 0x40000080); }},
        {"non-code function section", [](auto& image) { put32(image.bytes, kSections + 36, kDataFlags); }},
        {"discardable code section", [](auto& image) { put32(image.bytes, kSections + 36, kCodeFlags | 0x02000000); }},
        {"invalid function Begin/End", [](auto& image) { put32(image.bytes, kPdata + 12 + 4, kFunction); }},
        {"function end past image", [](auto& image) { put32(image.bytes, kPdata + 12 + 4, UINT32_MAX); }},
        {"function range straddles section", [](auto& image) { put32(image.bytes, kPdata + 12 + 4, 0x2006); }},
        {"function in virtual zero-fill, not initialized raw code", [](auto& image) {
             put32(image.bytes, kSections + 8, 0x400); put32(image.bytes, kPdata + 24, 0x1200);
             put32(image.bytes, kPdata + 28, 0x1206);
         }},
        {"pdata in virtual zero-fill, not initialized raw data", [](auto& image) {
             put32(image.bytes, kSections + 2 * 40 + 8, 0x400);
             put32(image.bytes, kOptional + 112 + 3 * 8, kPdata + 0x200);
         }},
        {"unwind points into code", [](auto& image) { put32(image.bytes, kPdata + 12 + 8, 0x1000); }},
        {"unwind points into headers", [](auto& image) { put32(image.bytes, kPdata + 12 + 8, 0x200); }},
        {"unwind RVA unaligned/indirect", [](auto& image) { put32(image.bytes, kPdata + 12 + 8, kUnwind + 1); }},
        {"unwind RVA wraps", [](auto& image) { put32(image.bytes, kPdata + 12 + 8, 0xfffffffc); }},
        {"unwind exceeds virtual section", [](auto& image) { put32(image.bytes, kSections + 3 * 40 + 8, 2); }},
        {"unwind in virtual zero-fill, not initialized raw data", [](auto& image) {
             put32(image.bytes, kSections + 3 * 40 + 8, 0x400);
             put32(image.bytes, kPdata + 12 + 8, kUnwind + 0x200);
         }},
        {"unsorted pdata", [](auto& image) { put32(image.bytes, kPdata + 24, 0x1008); put32(image.bytes, kPdata + 28, 0x100e); }},
        {"duplicate pdata", [](auto& image) { put32(image.bytes, kPdata + 24, kFunction); put32(image.bytes, kPdata + 28, kFunction + 6); }},
        {"overlapping pdata", [](auto& image) { put32(image.bytes, kPdata + 24, kFunction + 1); put32(image.bytes, kPdata + 28, kFunction + 7); }},
        {"unwind version 2", [](auto& image) { image.bytes[kUnwind] = 2; }},
        {"unwind exception handler", [](auto& image) { image.bytes[kUnwind] = 9; }},
        {"chained unwind", [](auto& image) { image.bytes[kUnwind] = 0x21; }},
        {"nonzero prologue", [](auto& image) { image.bytes[kUnwind + 1] = 1; }},
        {"unwind codes", [](auto& image) { image.bytes[kUnwind + 2] = 1; }},
        {"frame register/offset", [](auto& image) { image.bytes[kUnwind + 3] = 0x15; }},
    };
    const auto replacement = mov(27);
    for (const auto& [label, configure] : scenarios) {
        auto image = std::make_shared<ReadOnlyImage>();
        configure(*image);
        expect_refusal(check, std::string("malformed PE/RVA/pdata/unwind: ") + label, image,
                       {kBase + kFunction, replacement, {}});
    }
    auto overPdata = std::make_shared<ReadOnlyImage>();
    const uint32_t directorySize = static_cast<uint32_t>((hx::patch_admission_limits::max_runtime_functions + 1) * 12);
    const uint32_t imageSize = 0x100000;
    overPdata->bytes.resize(imageSize);
    overPdata->modules[0].size = imageSize;
    overPdata->mappings.clear();
    overPdata->mappings.push_back({kBase, imageSize, kBase, 0x80, 0x20, kCommit, kImage});
    put16(overPdata->bytes, kNt + 6, 3);
    put32(overPdata->bytes, kOptional + 56, imageSize);
    put32(overPdata->bytes, kSections + 2 * 40 + 8, imageSize - kPdata);
    put32(overPdata->bytes, kSections + 2 * 40 + 16, imageSize - kPdata);
    put32(overPdata->bytes, kOptional + 116 + 3 * 8, directorySize);
    const uint32_t overCount = directorySize / 12;
    for (uint32_t i = 3; i < overCount; ++i) {
        // Keep the table sorted so the Expert binary search has spec-shaped input.
        put32(overPdata->bytes, kPdata + i * 12, 0x1100 + i * 4);
        put32(overPdata->bytes, kPdata + i * 12 + 4, 0x1100 + i * 4 + 4);
    }
    // The single unwind blob lives inside the (huge) .pdata virtual range; one
    // filler entry's EndAddress slot overlaps it, so restore the leaf-unwind bytes
    // after filling. Only BeginAddress values matter for the sorted search.
    put32(overPdata->bytes, kUnwind, 1);
    const auto overStrict = hx::admit_patch(overPdata->source(), {kBase + kFunction, replacement, {}});
    check(!overStrict && overStrict.status.code == Code::BoundsExceeded &&
              std::string(overStrict.status.reason_text()).find("65537") != std::string::npos &&
              std::string(overStrict.status.reason_text()).find("65536") != std::string::npos,
          std::string("admission bounds: oversized pdata names the count and the bound: ") +
              overStrict.status.reason_text());
    check(overPdata->readCalls == 4, "admission bounds: oversized pdata never starts a pdata read");
    overPdata->reset_calls();
    const auto overExpert = hx::admit_patch(overPdata->source(), {kBase + kFunction, replacement, {}}, true);
    check(static_cast<bool>(overExpert) && overExpert.certificate,
          std::string("admission bounds: Expert locates the origin entry by binary search despite an inflated "
                      "exception directory count: ") + overExpert.status.reason_text());
}

void mapping_and_source_tests(const Check& check) {
    using Scenario = std::pair<const char*, std::function<void(ReadOnlyImage&)>>;
    const std::vector<Scenario> scenarios{
        {"module range wraps", [](auto& image) { image.modules[0] = {UINTPTR_MAX - 4, 8}; }},
        {"oversized image", [](auto& image) { image.modules[0].size = hx::patch_admission_limits::max_image_size + 1; }},
        {"duplicate module", [](auto& image) { image.modules.push_back(image.modules[0]); }},
        {"overlapping module", [](auto& image) { image.modules.push_back({kBase + kPage, kPage}); }},
        {"over-limit modules", [](auto& image) { image.modules.resize(hx::patch_admission_limits::max_modules + 1, image.modules[0]); }},
        {"module enumeration failure", [](auto& image) { image.moduleFailure = true; }},
        {"module enumeration throws", [](auto& image) { image.moduleThrow = true; }},
        {"unknown architecture", [](auto& image) { image.identity.architecture = hx::PatchAdmissionArchitecture::Unknown; }},
        {"x86 architecture", [](auto& image) { image.identity.architecture = hx::PatchAdmissionArchitecture::X86; }},
        {"held process exited", [](auto& image) { image.identity.running = false; }},
        {"zero PID", [](auto& image) { image.identity.pid = 0; }},
        {"zero session", [](auto& image) { image.identity.id = 0; }},
        {"zero mapping size", [](auto& image) { image.mappings[0].size = 0; }},
        {"mapping address wraps", [](auto& image) { image.mappings[0].size = SIZE_MAX; }},
        {"mapping base misses queried address", [](auto& image) { --image.mappings[0].base; }},
        {"mapping overextends image", [](auto& image) { image.mappings[4].size += kPage; }},
        {"allocation base mismatch", [](auto& image) { image.mappings[1].allocationBase += kPage; }},
        {"invalid allocation protection", [](auto& image) { image.mappings[1].allocationProtection = 0; }},
        {"invalid mapping protection", [](auto& image) { image.mappings[1].protection = 3; }},
        {"non-executable code mapping", [](auto& image) { image.mappings[1].protection = 2; }},
        {"execute-only code is not exact-readable", [](auto& image) { image.mappings[1].protection = 0x10; }},
        {"guarded code", [](auto& image) { image.mappings[1].protection |= 0x100; }},
        {"reserved code", [](auto& image) { image.mappings[1].state = kReserve; image.mappings[1].protection = 0; }},
        {"uncommitted metadata", [](auto& image) { image.mappings[3].state = kReserve; image.mappings[3].protection = 0; }},
        {"no-access headers", [](auto& image) { image.mappings[0].protection = 1; }},
        {"guarded unwind", [](auto& image) { image.mappings[4].protection |= 0x100; }},
        {"metadata not MEM_IMAGE", [](auto& image) { image.mappings[3].type = kPrivate; }},
    };
    const auto replacement = mov(27);
    for (const auto& [label, configure] : scenarios) {
        auto image = std::make_shared<ReadOnlyImage>();
        configure(*image);
        expect_refusal(check, std::string("source/mapping refusal: ") + label, image,
                       {kBase + kFunction, replacement, {}});
    }
    auto image = std::make_shared<ReadOnlyImage>();
    image->queryChunk = 1;
    expect_refusal(check, "mapping scan is explicitly bounded", image,
                   {kBase + kFunction, replacement, {}}, Code::BoundsExceeded);
    check(image->queryCalls == hx::patch_admission_limits::max_mappings && image->readCalls == 0,
          "admission bounds: mapping scan stops at the cap before any PE read");
    auto source = image->source();
    source.owner.reset();
    check(hx::admit_patch(source, {kBase + kFunction, replacement, {}}).status.code == Code::InvalidSource,
          "admission source: missing held owner is refused");
    source = image->source();
    source.read = nullptr;
    check(hx::admit_patch(source, {kBase + kFunction, replacement, {}}).status.code == Code::InvalidSource,
          "admission source: missing exact read callback is refused");
    image = std::make_shared<ReadOnlyImage>();
    image->moduleBadAlloc = true;
    expect_refusal(check, "metadata allocation failure is an explicit transactional error", image,
                   {kBase + kFunction, replacement, {}}, Code::ResourceFailure);
}

void stopped_view_and_changed_evidence_tests(const Check& check) {
    auto image = std::make_shared<ReadOnlyImage>();
    const auto result = admit_mov(image);
    if (!result) { check(false, "admission stopped: setup certificate"); return; }
    const auto& certificate = *result.certificate;
    for (size_t offset = 0; offset <= 6; ++offset) {
        auto stopped = image->stopped();
        stopped.threads[0].rip = kBase + kFunction + offset;
        const auto status = hx::recheck_patch_admission(certificate, stopped, ByteState::Original);
        check(offset == 0 || offset >= 5 ? static_cast<bool>(status) : status.code == Code::UnsafeInstructionPointer,
              "admission stopped: every interior immediate RIP refuses; entry/ret/outside span are preserved");
    }
    using StopScenario = std::pair<const char*, std::function<void(hx::PatchAdmissionStoppedView&)>>;
    const std::vector<StopScenario> stopScenarios{
        {"missing completeness", [](auto& stop) { stop.complete = false; }},
        {"wrong PID", [](auto& stop) { ++stop.pid; }},
        {"wrong session", [](auto& stop) { ++stop.sessionID; }},
        {"no owner", [](auto& stop) { stop.sessionOwner.reset(); }},
        {"different held owner", [](auto& stop) { stop.sessionOwner = std::make_shared<int>(1); }},
        {"empty threads", [](auto& stop) { stop.threads.clear(); }},
        {"too many threads", [](auto& stop) { stop.threads.resize(hx::patch_admission_limits::max_threads + 1); }},
        {"unknown RIP", [](auto& stop) { stop.threads[1].ripKnown = false; }},
        {"zero RIP", [](auto& stop) { stop.threads[1].rip = 0; }},
        {"noncanonical RIP", [](auto& stop) { stop.threads[1].rip = UINTPTR_MAX; }},
        {"zero TID", [](auto& stop) { stop.threads[1].tid = 0; }},
        {"duplicate TID", [](auto& stop) { stop.threads[1].tid = stop.threads[0].tid; }},
    };
    for (const auto& [label, configure] : stopScenarios) {
        auto stopped = image->stopped();
        configure(stopped);
        const auto bytes = image->bytes;
        const auto maps = image->mappings;
        const auto status = hx::recheck_patch_admission(certificate, stopped, ByteState::Original);
        check(status.code == Code::InvalidStop && image->bytes == bytes && image->mappings == maps,
              std::string("admission stopped refusal: ") + label);
    }
    auto stopped = image->stopped();
    stopped.sessionOwner = std::shared_ptr<void>(stopped.sessionOwner, image->bytes.data());
    check(hx::recheck_patch_admission(certificate, stopped, ByteState::Original).code == Code::InvalidStop,
          "admission stopped: aliased but different callback owner pointer refuses");
    stopped = image->stopped();
    stopped.sessionOwner = std::shared_ptr<void>(image.get(), [](void*) {});
    check(hx::recheck_patch_admission(certificate, stopped, ByteState::Original).code == Code::InvalidStop,
          "admission stopped: same pointer/PID/session without the held ownership control block refuses");
    stopped = image->stopped();
    check(hx::recheck_patch_admission(certificate, stopped, static_cast<ByteState>(9)).code == Code::InvalidStop,
          "admission stopped: invalid expected-state enum refuses");

    using Scenario = std::pair<const char*, std::function<void(ReadOnlyImage&)>>;
    const std::vector<Scenario> changes{
        {"PID reuse", [](auto& model) { ++model.identity.pid; }},
        {"held session replacement", [](auto& model) { ++model.identity.id; }},
        {"held target exit", [](auto& model) { model.identity.running = false; }},
        {"machine", [](auto& model) { put16(model.bytes, kNt + 4, 0x14c); }},
        {"time stamp", [](auto& model) { ++model.bytes[kNt + 8]; }},
        {"checksum", [](auto& model) { ++model.bytes[kOptional + 64]; }},
        {"SizeOfImage", [](auto& model) { put32(model.bytes, kOptional + 56, kImageSize - kPage); }},
        {"header padding/identity", [](auto& model) { ++model.bytes[0x300]; }},
        {"section name provenance", [](auto& model) { ++model.bytes[kSections]; }},
        {"unrelated pdata entry", [](auto& model) { put32(model.bytes, kPdata, 0x1001); }},
        {"selected pdata entry", [](auto& model) { put32(model.bytes, kPdata + 16, kFunction + 7); }},
        {"unwind", [](auto& model) { model.bytes[kUnwind + 1] = 1; }},
        {"original immediate", [](auto& model) { ++model.bytes[kFunction + 1]; }},
        {"ret continuation", [](auto& model) { model.bytes[kFunction + 5] = 0x90; }},
        {"code protection", [](auto& model) { model.mappings[1].protection = 0x40; }},
        {"code non-executable", [](auto& model) { model.mappings[1].protection = 2; }},
        {"allocation protection", [](auto& model) { model.mappings[1].allocationProtection = 0x40; }},
        {"allocation base", [](auto& model) { model.mappings[1].allocationBase += kPage; }},
        {"unused image mapping", [](auto& model) { model.mappings[2].protection = 4; }},
        {"module list", [](auto& model) { model.modules.clear(); }},
    };
    for (const auto& [label, configure] : changes) {
        auto changed = std::make_shared<ReadOnlyImage>();
        const auto admitted = admit_mov(changed);
        if (!admitted) { check(false, "admission changed evidence: setup certificate"); continue; }
        auto stop = changed->stopped();
        configure(*changed);
        const auto bytes = changed->bytes;
        const auto maps = changed->mappings;
        const auto status = hx::recheck_patch_admission(*admitted.certificate, stop, ByteState::Original);
        check(!status && changed->bytes == bytes && changed->mappings == maps,
              std::string("admission recheck: changed held PE/bytes/mapping refuses transactionally: ") + label);
    }
}

void cave_tests(const Check& check) {
    auto image = std::make_shared<ReadOnlyImage>();
    const auto replacement = jump(image->ownedCave.address);
    const auto result = hx::admit_patch(image->source(), {kBase + kFunction, replacement, image->ownedCave});
    check(static_cast<bool>(result) && image->lastCaveRequirement == CaveRequirement::OwnedUnpublished,
          "admission cave: exact rel32 into caller-validated owned unpublished executable reservation");
    if (!result) return;
    const auto& data = result.certificate->data();
    check(data.kind == hx::PatchAdmissionKind::JumpRel32 && data.cave == image->ownedCave &&
          data.caveMappings.size() == 1 && data.caveMappings[0] == image->mappings.back() &&
          data.installedBody[0] == 0xe9 && data.installedBody[5] == 0xc3 &&
          data.installedBoundaries == data.originalBoundaries,
          "admission cave: installed E9/unchanged ret boundaries and complete cave mapping are explicit");
    auto stopped = image->stopped();
    check(static_cast<bool>(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Original)),
          "admission cave: unpublished exact Original-state pre-apply recheck");
    stopped.threads[2].rip = image->ownedCave.address;
    check(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Original).code == Code::UnsafeInstructionPointer,
          "admission cave: supposedly unpublished cave cannot already contain a stopped RIP");
    image->put_body(data.installedBody);
    image->caveUnpublished = false;
    const auto bytes = image->bytes;
    check(static_cast<bool>(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Installed)) &&
          image->lastCaveRequirement == CaveRequirement::OwnedRetainedImmutable && image->bytes == bytes,
          "admission cave: entry-only undo permits cave occupancy only with retained immutable ownership, never cave mutation/free");
    image->bytes[kFunction + 1] ^= 1;
    check(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Installed).code == Code::ChangedBytes,
          "admission cave: a changed installed E9 displacement refuses even if instruction length is unchanged");
    image->bytes[kFunction + 1] ^= 1;
    stopped.threads[2].rip = image->ownedCave.address + image->ownedCave.span - 1;
    check(static_cast<bool>(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Installed)),
          "admission cave: undo retains the whole immutable reservation, including undecoded interior RIPs");
    image->caveRetainedImmutable = false;
    check(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Installed).code == Code::CaveRefused,
          "admission cave: occupied Installed-state undo refuses without retained immutable ownership");
    image->caveRetainedImmutable = true;
    image->mappings.back().protection = 0x20;
    check(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Installed).code == Code::ChangedMapping,
          "admission cave: even executable cave mapping changes invalidate undo certificate");

    using Scenario = std::pair<const char*, std::function<void(ReadOnlyImage&)>>;
    const std::vector<Scenario> badCaves{
        {"unowned executable scratch", [](auto& model) { model.caveOwned = false; }},
        {"already published", [](auto& model) { model.caveUnpublished = false; }},
        {"non-executable", [](auto& model) { model.mappings.back().protection = 4; }},
        {"guarded executable", [](auto& model) { model.mappings.back().protection |= 0x100; }},
        {"reserved memory", [](auto& model) { model.mappings.back().state = kReserve; model.mappings.back().protection = 0; }},
        {"wrong allocation base", [](auto& model) { ++model.mappings.back().allocationBase; }},
        {"image mapping not owned private cave", [](auto& model) { model.mappings.back().type = kImage; }},
        {"zero span", [](auto& model) { model.set_cave(model.ownedCave.address, 0); }},
        {"over-limit span", [](auto& model) { model.set_cave(model.ownedCave.address, hx::patch_admission_limits::max_cave_size + 1); }},
        {"overlapping image", [](auto& model) { model.set_cave(kBase + 0x2000); }},
    };
    for (const auto& [label, configure] : badCaves) {
        auto model = std::make_shared<ReadOnlyImage>();
        configure(*model);
        const auto instruction = jump(model->ownedCave.address);
        expect_refusal(check, std::string("owned cave refusal: ") + label, model,
                       {kBase + kFunction, instruction, model->ownedCave});
    }
    auto model = std::make_shared<ReadOnlyImage>();
    auto source = model->source();
    source.validate_cave = nullptr;
    const auto instruction = jump(model->ownedCave.address);
    check(hx::admit_patch(source, {kBase + kFunction, instruction, model->ownedCave}).status.code == Code::CaveRefused,
          "admission cave: an address/span alone never substitutes for caller ownership validation");
    expect_refusal(check, "wrong E9 destination", model,
                   {kBase + kFunction, instruction, {model->ownedCave.address + 1, model->ownedCave.span}}, Code::UnsupportedPatch);
    expect_refusal(check, "missing E9 cave declaration", model,
                   {kBase + kFunction, instruction, {}}, Code::UnsupportedPatch);
    expect_refusal(check, "partial cave reservation is not caller-owned span", model,
                   {kBase + kFunction, instruction, {model->ownedCave.address, model->ownedCave.span - 1}}, Code::CaveRefused);
    for (const int64_t displacement : {int64_t{INT32_MIN}, int64_t{INT32_MAX}}) {
        model = std::make_shared<ReadOnlyImage>();
        const uintptr_t destination = static_cast<uintptr_t>(static_cast<int64_t>(kBase + kFunction + 5) + displacement);
        model->set_cave(destination);
        const auto edge = jump(destination);
        check(static_cast<bool>(hx::admit_patch(model->source(), {kBase + kFunction, edge, model->ownedCave})),
              "admission pure rel32: independent signed destination arithmetic admits both int32 endpoints");
    }
    model = std::make_shared<ReadOnlyImage>();
    model->set_cave(kBase + kFunction + 5 + uintptr_t{INT32_MAX} + 1);
    const auto outOfRange = jump(model->ownedCave.address);
    expect_refusal(check, "unreachable positive rel32 destination cannot wrap into a cave", model,
                   {kBase + kFunction, outOfRange, model->ownedCave}, Code::UnsupportedPatch);
    for (size_t call = 1; call <= 4; ++call) {
        model = std::make_shared<ReadOnlyImage>();
        model->failCave = call;
        const auto detour = jump(model->ownedCave.address);
        expect_refusal(check, "every caller cave ownership/lifecycle check failure refuses", model,
                       {kBase + kFunction, detour, model->ownedCave}, Code::CaveRefused);
    }
    for (size_t call : {size_t{6}, size_t{12}}) {
        model = std::make_shared<ReadOnlyImage>();
        model->failQuery = call;
        const auto detour = jump(model->ownedCave.address);
        expect_refusal(check, "initial/final cave mapping query failure refuses", model,
                       {kBase + kFunction, detour, model->ownedCave}, Code::ReadFailure);
    }
}

void cross_mapping_tests(const Check& check) {
    auto image = std::make_shared<ReadOnlyImage>();
    const auto seed = image->bytes;
    constexpr uint32_t nt = 0xf00;
    constexpr uint32_t optional = nt + 24;
    constexpr uint32_t sections = optional + 240;
    constexpr uint32_t function = 0x2ffd;
    constexpr uint32_t pdata = 0x5ff0;
    constexpr uint32_t unwind = 0x7000;
    constexpr uint32_t size = 0x8000;
    image->bytes.assign(size, 0);
    std::copy_n(seed.begin(), 64, image->bytes.begin());
    std::copy_n(seed.begin() + kNt, 264, image->bytes.begin() + nt);
    std::copy_n(seed.begin() + kSections, 160, image->bytes.begin() + sections);
    put32(image->bytes, 60, nt);
    put32(image->bytes, optional + 16, 0x2010);
    put32(image->bytes, optional + 56, size);
    put32(image->bytes, optional + 60, 0x2000);
    put32(image->bytes, optional + 112 + 3 * 8, pdata);
    const std::array<uint32_t, 4> rvas{0x2000, 0x4000, 0x5000, unwind};
    const std::array<uint32_t, 4> extents{0x2000, 0x200, 0x2000, 0x200};
    const std::array<uint32_t, 4> rawAddresses{0x2000, 0x4000, 0x4200, 0x6200};
    for (size_t i = 0; i < 4; ++i) {
        put32(image->bytes, sections + i * 40 + 8, extents[i]);
        put32(image->bytes, sections + i * 40 + 12, rvas[i]);
        put32(image->bytes, sections + i * 40 + 16, extents[i]);
        put32(image->bytes, sections + i * 40 + 20, rawAddresses[i]);
    }
    const std::array<uint32_t, 3> functions{0x2010, 0x2020, function};
    for (size_t i = 0; i < functions.size(); ++i) {
        const auto body = mov(42);
        std::copy(body.begin(), body.end(), image->bytes.begin() + functions[i]);
        image->bytes[functions[i] + 5] = 0xc3;
        put32(image->bytes, pdata + i * 12, functions[i]);
        put32(image->bytes, pdata + i * 12 + 4, functions[i] + 6);
        put32(image->bytes, pdata + i * 12 + 8, unwind);
    }
    image->bytes[unwind] = 1;
    image->modules[0].size = size;
    image->mappings.clear();
    const std::array<uint32_t, 8> protections{2, 4, 0x20, 0x40, 2, 2, 4, 2};
    for (size_t i = 0; i < protections.size(); ++i) {
        if (!image->mappings.empty() && image->mappings.back().protection == protections[i])
            image->mappings.back().size += kPage;
        else image->mappings.push_back({kBase + i * kPage, kPage, kBase, 0x80, protections[i], kCommit, kImage});
    }
    image->mappings.push_back({image->ownedCave.address, kPage, image->ownedCave.address, 0x40, 0x40, kCommit, kPrivate});
    const auto replacement = mov(27);
    const auto result = hx::admit_patch(image->source(), {kBase + function, replacement, {}});
    check(static_cast<bool>(result), "admission cross-mapping: complete optional/header/section/pdata/function reads span validated regions");
    if (result) {
        auto stopped = image->stopped();
        stopped.threads[0].rip = kBase + function;
        stopped.threads[1].rip = kBase + function + 5;
        stopped.threads[2].rip = kBase + functions[0];
        check(result.certificate->data().pe.ntHeaderOffset == nt &&
              result.certificate->data().pe.sectionTableOffset == sections &&
              result.certificate->data().headers.size() == 0x2000 && result.certificate->data().pe.pdataRva == pdata &&
              static_cast<bool>(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Original)),
              "admission cross-mapping: entry and unchanged ret on different executable pages recheck completely");
        stopped.threads[0].rip = kBase + 0x3000;
        check(hx::recheck_patch_admission(*result.certificate, stopped, ByteState::Original).code == Code::UnsafeInstructionPointer,
              "admission cross-mapping: page/region boundary inside imm32 is not an instruction boundary");
    }
    image = std::make_shared<ReadOnlyImage>();
    image->set_cave(image->ownedCave.address, 2 * kPage);
    image->mappings.back().size = kPage;
    image->mappings.push_back({image->ownedCave.address + kPage, kPage, image->ownedCave.address, 0x40, 0x20, kCommit, kPrivate});
    const auto detour = jump(image->ownedCave.address);
    const auto caveResult = hx::admit_patch(image->source(), {kBase + kFunction, detour, image->ownedCave});
    check(caveResult && caveResult.certificate->data().caveMappings.size() == 2,
          "admission cross-mapping: entire caller-owned multi-region executable cave is captured");
    if (caveResult) {
        auto stopped = image->stopped();
        stopped.threads[2].rip = image->ownedCave.address + kPage + 1;
        check(hx::recheck_patch_admission(*caveResult.certificate, stopped, ByteState::Original).code == Code::UnsafeInstructionPointer,
              "admission cross-mapping: whole unpublished cave span, not just entry, must be unoccupied");
        image->put_body(caveResult.certificate->data().installedBody);
        image->caveUnpublished = false;
        check(static_cast<bool>(hx::recheck_patch_admission(*caveResult.certificate, stopped, ByteState::Installed)),
              "admission cross-mapping: entry-only undo keeps occupied multi-region cave immutable");
        image->mappings.back().protection = 0x40;
        check(hx::recheck_patch_admission(*caveResult.certificate, stopped, ByteState::Installed).code == Code::ChangedMapping,
              "admission cross-mapping: changing a non-entry cave region invalidates retained undo admission");
    }
}

void complete_read_and_drift_tests(const Check& check) {
    auto baseline = std::make_shared<ReadOnlyImage>();
    const auto admitted = admit_mov(baseline);
    if (!admitted) { check(false, "admission read faults: setup certificate"); return; }
    const size_t reads = baseline->readCalls;
    const size_t queries = baseline->queryCalls;
    const size_t sessions = baseline->sessionCalls;
    check(reads == 11 && queries == 10 && baseline->moduleCalls == 2,
          "admission reads: all metadata and complete body are read twice with bounded mapping requery");
    const auto replacement = mov(27);
    for (const Transfer transfer : {Transfer::FalseNone, Transfer::TrueShort, Transfer::FalseShort,
                                    Transfer::FalseFull, Transfer::TrueZero, Transfer::TrueOver}) {
        for (size_t call = 1; call <= reads; ++call) {
            auto image = std::make_shared<ReadOnlyImage>();
            image->failRead = call;
            image->transfer = transfer;
            expect_refusal(check, "every metadata/body/readback false/short/zero/overreported transfer refuses", image,
                           {kBase + kFunction, replacement, {}}, Code::ReadFailure);
        }
    }
    for (size_t call = 1; call <= queries; ++call) {
        auto image = std::make_shared<ReadOnlyImage>();
        image->failQuery = call;
        expect_refusal(check, "every image mapping query failure refuses", image,
                       {kBase + kFunction, replacement, {}}, Code::ReadFailure);
    }
    for (size_t call = 1; call <= sessions; ++call) {
        auto image = std::make_shared<ReadOnlyImage>();
        image->failSession = call;
        expect_refusal(check, "every held-session query failure refuses", image,
                       {kBase + kFunction, replacement, {}}, Code::SessionUnavailable);
    }
    for (size_t call = 1; call <= 2; ++call) {
        auto image = std::make_shared<ReadOnlyImage>();
        image->failModules = call;
        expect_refusal(check, "initial/final complete module enumeration failure refuses", image,
                       {kBase + kFunction, replacement, {}}, Code::ReadFailure);
    }
    baseline->reset_calls();
    check(static_cast<bool>(hx::recheck_patch_admission(*admitted.certificate, baseline->stopped(), ByteState::Original)),
          "admission read faults: establish complete stopped recheck call set");
    const size_t recheckReads = baseline->readCalls;
    const size_t recheckQueries = baseline->queryCalls;
    const size_t recheckSessions = baseline->sessionCalls;
    for (const Transfer transfer : {Transfer::FalseNone, Transfer::TrueShort, Transfer::FalseShort,
                                    Transfer::FalseFull, Transfer::TrueZero, Transfer::TrueOver}) {
        for (size_t call = 1; call <= recheckReads; ++call) {
            auto image = std::make_shared<ReadOnlyImage>();
            const auto result = admit_mov(image);
            if (!result) { check(false, "admission recheck faults: setup certificate"); continue; }
            image->reset_calls();
            image->failRead = call;
            image->transfer = transfer;
            const auto bytes = image->bytes;
            const auto maps = image->mappings;
            const auto status = hx::recheck_patch_admission(*result.certificate, image->stopped(), ByteState::Original);
            check(status.code == Code::ReadFailure && image->bytes == bytes && image->mappings == maps,
                  "admission stopped: every metadata/body/readback transfer fault refuses before any mutation");
        }
    }
    for (size_t call = 1; call <= recheckQueries; ++call) {
        auto image = std::make_shared<ReadOnlyImage>();
        const auto result = admit_mov(image);
        if (!result) { check(false, "admission recheck query faults: setup certificate"); continue; }
        image->reset_calls();
        image->failQuery = call;
        check(hx::recheck_patch_admission(*result.certificate, image->stopped(), ByteState::Original).code == Code::ReadFailure,
              "admission stopped: every mapping requery failure refuses");
    }
    for (size_t call = 1; call <= recheckSessions; ++call) {
        auto image = std::make_shared<ReadOnlyImage>();
        const auto result = admit_mov(image);
        if (!result) { check(false, "admission recheck session faults: setup certificate"); continue; }
        image->reset_calls();
        image->failSession = call;
        check(hx::recheck_patch_admission(*result.certificate, image->stopped(), ByteState::Original).code == Code::SessionUnavailable,
              "admission stopped: every held-session query failure refuses");
    }
    for (size_t call = 1; call <= 2; ++call) {
        auto image = std::make_shared<ReadOnlyImage>();
        const auto result = admit_mov(image);
        if (!result) { check(false, "admission recheck module faults: setup certificate"); continue; }
        image->reset_calls();
        image->failModules = call;
        check(hx::recheck_patch_admission(*result.certificate, image->stopped(), ByteState::Original).code == Code::ReadFailure,
              "admission stopped: initial/final complete module enumeration failure refuses");
    }
    for (const Drift drift : {Drift::Body, Drift::Ret, Drift::Headers, Drift::Pdata, Drift::Unwind,
                              Drift::Mapping, Drift::PID, Drift::Session, Drift::Exit, Drift::Module}) {
        auto image = std::make_shared<ReadOnlyImage>();
        image->driftRead = 7;
        image->drift = drift;
        const auto result = admit_mov(image);
        check(!result && !result.certificate,
              "admission drift: body/PE/pdata/unwind/mapping/session drift between full reads never issues certificate");
        image = std::make_shared<ReadOnlyImage>();
        const auto prepared = admit_mov(image);
        if (!prepared) { check(false, "admission stopped drift: setup certificate"); continue; }
        image->reset_calls();
        image->driftRead = 7;
        image->drift = drift;
        check(!hx::recheck_patch_admission(*prepared.certificate, image->stopped(), ByteState::Original),
              "admission stopped drift: changed evidence during recheck refuses");
    }
    for (const Drift drift : {Drift::CaveMapping, Drift::CaveOwnership}) {
        auto image = std::make_shared<ReadOnlyImage>();
        const auto instruction = jump(image->ownedCave.address);
        image->driftRead = 11;
        image->drift = drift;
        const auto result = hx::admit_patch(image->source(), {kBase + kFunction, instruction, image->ownedCave});
        check(!result && !result.certificate, "admission cave drift: ownership/mapping changes after initial cave validation refuse");
    }
}

void vendor_pe_layout_tests(const Check& check) {
    // A vendor packer may list an extra section out of RVA order with a
    // virtual/file overlap, misaligned raw bytes and a raw pointer inside the
    // headers. Strict admission still refuses that table; Expert admission
    // accepts a valid origin because the origin/pdata/unwind ranges stay unique.
    auto strict = std::make_shared<ReadOnlyImage>();
    auto tolerant = std::make_shared<ReadOnlyImage>();
    for (ReadOnlyImage* image : {strict.get(), tolerant.get()}) {
        std::vector<uint8_t>& b = image->bytes;
        put16(b, kNt + 6, 5);
        const size_t s = kSections + 4 * 40;
        std::memcpy(b.data() + s, ".vend", 5);
        put32(b, s + 8, 0x200);       // virtual size
        put32(b, s + 12, 0x4100);     // RVA after .xdata, overlapping its rounded end
        put32(b, s + 16, 0x201);      // raw size, not file-aligned
        put32(b, s + 20, 0x401);      // raw pointer, unaligned and in the headers
        put32(b, s + 36, kDataFlags);
    }
    const auto replacement = mov(27);
    const hx::PatchAdmissionRequest request{kBase + kFunction, replacement, {}};
    const auto strictResult = hx::admit_patch(strict->source(), request);
    check(!strictResult && !strictResult.certificate,
          "admission vendor layout: strict clean-image validation still refuses");
    const auto tolerantResult = hx::admit_patch(tolerant->source(), request, true);
    check(static_cast<bool>(tolerantResult) && tolerantResult.certificate,
          std::string("admission vendor layout: Expert tolerance admits a valid origin despite benign section-table anomalies: ") +
              (tolerantResult.status.reason_text()[0] ? tolerantResult.status.reason_text() : "ok"));

    // The optional-header AddressOfEntryPoint is image metadata, not the patch
    // origin. Vendor packers move it into data (or strip the code characteristic
    // from .text), so strict admission refuses the image while Expert tolerance
    // still certifies the origin and names the exact field when it does refuse.
    for (const uint32_t entry : {0x2000u, 0x4FF0u}) {
        auto image = std::make_shared<ReadOnlyImage>();
        put32(image->bytes, kOptional + 16, entry);
        const auto strictEntry = hx::admit_patch(image->source(), request);
        check(!strictEntry && strictEntry.status.code == Code::InvalidPeImage &&
                  std::string(strictEntry.status.reason_text()).find("AddressOfEntryPoint") != std::string::npos,
              "admission vendor layout: strict admission names the PE AddressOfEntryPoint field it refused");
        const auto tolerantEntry = hx::admit_patch(image->source(), request, true);
        check(static_cast<bool>(tolerantEntry) && tolerantEntry.certificate,
              std::string("admission vendor layout: Expert tolerance admits the origin regardless of PE AddressOfEntryPoint: ") +
                  tolerantEntry.status.reason_text());
    }

    // Denuvo-style combination: AddressOfEntryPoint in data, an exception
    // directory Size inflated to 100 MB, and a vendor section overlap, all at
    // once. Expert admission certifies the origin by binary search over the real
    // .pdata bytes; strict refuses and names the check it hit.
    {
        auto image = std::make_shared<ReadOnlyImage>();
        std::vector<uint8_t>& b = image->bytes;
        put32(b, kOptional + 16, 0x2000);
        put32(b, kOptional + 116 + 3 * 8, 100u * 1024u * 1024u);
        put16(b, kNt + 6, 5);
        const size_t s = kSections + 4 * 40;
        std::memcpy(b.data() + s, ".vend", 5);
        put32(b, s + 8, 0x200);
        put32(b, s + 12, 0x4100);
        put32(b, s + 16, 0x201);
        put32(b, s + 20, 0x401);
        put32(b, s + 36, kDataFlags);
        // The .pdata section holds 42 complete entries; fill the tail with
        // ascending BeginAddress values so the spec-shaped search has sorted input.
        for (uint32_t i = 3; i < 0x200 / 12; ++i) {
            put32(b, kPdata + i * 12, 0x1100 + i * 4);
            put32(b, kPdata + i * 12 + 4, 0x1100 + i * 4 + 4);
        }
        const auto strictAll = hx::admit_patch(image->source(), request);
        check(!strictAll && std::string(strictAll.status.reason_text()).find("section") != std::string::npos,
              std::string("admission vendor layout: strict names the failed check when every anomaly is present: ") +
                  strictAll.status.reason_text());
        const auto expertAll = hx::admit_patch(image->source(), request, true);
        check(static_cast<bool>(expertAll) && expertAll.certificate,
              std::string("admission vendor layout: Expert admits the origin with entry point, inflated exception "
                          "directory and section overlap at once: ") + expertAll.status.reason_text());
    }

    // The exit criterion for the vendor-gate series: every Denuvo-style anomaly
    // at once, plus a MID-FUNCTION origin. Expert certifies the containment window
    // at the origin; it must not require origin == BeginAddress (that is a strict
    // whole-leaf rule), the leaf body grammar, or frameless leaf unwind.
    {
        auto image = std::make_shared<ReadOnlyImage>();
        std::vector<uint8_t>& b = image->bytes;
        put32(b, kOptional + 16, 0x2000);                          // AddressOfEntryPoint in .rdata
        put32(b, kOptional + 32, 0x10000);                         // SizeOfImage % alignment != 0
        put32(b, kOptional + 60, kHeaders + 1);                    // SizeOfHeaders not file-aligned
        put32(b, kOptional + 116 + 3 * 8, 100u * 1024u * 1024u);   // inflated exception directory
        put16(b, kNt + 6, 5);
        const size_t s = kSections + 4 * 40;
        std::memcpy(b.data() + s, ".vend", 5);
        put32(b, s + 8, 0x200);
        put32(b, s + 12, 0x4100);
        put32(b, s + 16, 0x201);
        put32(b, s + 20, 0x401);
        put32(b, s + 36, kDataFlags);
        for (uint32_t i = 3; i < 0x200 / 12; ++i) {
            put32(b, kPdata + i * 12, 0x1100 + i * 4);
            put32(b, kPdata + i * 12 + 4, 0x1100 + i * 4 + 4);
        }
        const uintptr_t midOrigin = kBase + kFunction + 1;   // inside function 1, not its BeginAddress
        const auto midJump = jump_from(midOrigin, image->ownedCave.address);
        const hx::PatchAdmissionRequest midRequest{midOrigin, midJump, image->ownedCave};
        const auto midStrict = hx::admit_patch(image->source(), midRequest);
        const std::string midStrictReason = midStrict.status.reason_text();
        check(!midStrict && (midStrictReason.find("section") != std::string::npos ||
                             midStrictReason.find("header") != std::string::npos ||
                             midStrictReason.find("directory") != std::string::npos),
              std::string("admission vendor layout: strict names the failed check for the all-anomaly mid-function origin: ") +
                  midStrictReason);
        const auto midExpert = hx::admit_patch(image->source(), midRequest, true);
        check(static_cast<bool>(midExpert) && midExpert.certificate,
              std::string("admission vendor layout: Expert admits a mid-function origin with every vendor anomaly at once: ") +
                  midExpert.status.reason_text());
        if (midExpert) {
            const auto& evidence = midExpert.certificate->data();
            check(evidence.functionIdentity.beginRva == kFunction &&
                      evidence.functionIdentity.endRva == kFunction + 6 &&
                      evidence.function.address == midOrigin && evidence.function.size == 5 &&
                      evidence.originalBody == std::vector<uint8_t>({0x02, 0x00, 0x00, 0x00, 0xc3}),
                  "admission vendor layout: Expert certifies containment plus a five-byte whole-instruction window at the origin");
            auto stopped = image->stopped();
            // No stopped RIP sits inside the certified window, so both states verify.
            stopped = {image, image->identity.pid, image->identity.id, true,
                       {{7352, kBase + kFunction, true}, {7353, kBase + 0x1020, true}}};
            check(static_cast<bool>(hx::recheck_patch_admission(*midExpert.certificate, stopped, ByteState::Original)),
                  "admission vendor layout: mid-function Expert certificate rechecks in Original state");
            std::copy(evidence.installedBody.begin(), evidence.installedBody.end(),
                      image->bytes.begin() + (midOrigin - kBase));
            image->caveUnpublished = false;
            check(static_cast<bool>(hx::recheck_patch_admission(*midExpert.certificate, stopped, ByteState::Installed)),
                  "admission vendor layout: mid-function Expert certificate rechecks in Installed state");
        }

        // Actionable diagnostic: name the origin and the predecessor entry.
        auto plain = std::make_shared<ReadOnlyImage>();
        const auto outside = hx::admit_patch(plain->source(), {kBase + 0x1030, mov(27), {}}, true);
        const std::string outsideReason = outside.status.reason_text();
        check(!outside && outsideReason.find("0x1030") != std::string::npos &&
                  outsideReason.find("0x1020") != std::string::npos &&
                  outsideReason.find("0x1026") != std::string::npos,
              "admission vendor layout: containment refusal names the origin RVA and the predecessor Begin/End: " + outsideReason);
    }

    // Packers may shrink a section's file raw extent to zero. The loaded image
    // mapping is authoritative under Expert; the origin's code characteristics and
    // bytes are still checked. Strict keeps the file-provenance requirement.
    {
        auto image = std::make_shared<ReadOnlyImage>();
        put32(image->bytes, kSections + 16, 0);
        put32(image->bytes, kSections + 20, 0);
        const auto expertRaw = hx::admit_patch(image->source(), request, true);
        check(static_cast<bool>(expertRaw) && expertRaw.certificate &&
                  expertRaw.certificate->data().function.size == 6,
              std::string("admission vendor layout: Expert tolerates packer-shrunk raw extents because the mapped image is authoritative: ") +
                  expertRaw.status.reason_text());
        const auto strictRaw = hx::admit_patch(image->source(), request);
        check(!strictRaw && std::string(strictRaw.status.reason_text()).find("section") != std::string::npos,
              std::string("admission vendor layout: strict still requires file raw provenance: ") +
                  strictRaw.status.reason_text());
    }

    // Tolerance never guesses provenance: if the origin itself is covered by two
    // overlapping sections, both modes still refuse.
    auto ambiguous = std::make_shared<ReadOnlyImage>();
    {
        std::vector<uint8_t>& b = ambiguous->bytes;
        put16(b, kNt + 6, 5);
        const size_t s = kSections + 4 * 40;
        std::memcpy(b.data() + s, ".clash", 6);
        put32(b, s + 8, 0x1000);
        put32(b, s + 12, 0x1000);     // same RVA as .text
        put32(b, s + 16, 0x200);
        put32(b, s + 20, 0x400);
        put32(b, s + 36, kCodeFlags);
    }
    check(!hx::admit_patch(ambiguous->source(), request, true),
          "admission vendor layout: an ambiguous origin section is still refused under Expert");
}

} // namespace

void test_patch_admission(const std::function<void(bool, const std::string&)>& check) {
    pure_body_tests(check);
    certificate_tests(check);
    unsupported_origin_and_patch_tests(check);
    malformed_image_tests(check);
    vendor_pe_layout_tests(check);
    mapping_and_source_tests(check);
    stopped_view_and_changed_evidence_tests(check);
    cave_tests(check);
    cross_mapping_tests(check);
    complete_read_and_drift_tests(check);
}

#ifdef HX_PATCH_ADMISSION_TEST_MAIN
int main() {
    size_t passed = 0;
    size_t failed = 0;
    test_patch_admission([&](bool ok, const std::string& detail) {
        if (ok) ++passed;
        else {
            ++failed;
            std::fprintf(stderr, "FAIL: %s\n", detail.c_str());
        }
    });
    std::printf("patch admission: %zu passed, %zu failed (pure + read-only loaded-PE fault model)\n", passed, failed);
    return failed ? 1 : 0;
}
#endif
