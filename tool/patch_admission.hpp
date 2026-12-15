#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace hx {

namespace patch_admission_limits {
inline constexpr size_t max_modules = 512;
inline constexpr size_t max_image_size = 1024 * 1024 * 1024;
inline constexpr size_t max_headers = 64 * 1024;
inline constexpr size_t max_sections = 96;
inline constexpr size_t max_runtime_functions = 65536;
inline constexpr size_t max_mappings = 4096;
inline constexpr size_t max_cave_size = 1024 * 1024;
inline constexpr size_t max_threads = 4096;
} // namespace patch_admission_limits

enum class PatchAdmissionArchitecture { Unknown, X86, X64 };

struct PatchAdmissionSession {
    uint32_t pid = 0;
    uint64_t id = 0;
    bool running = false;
    PatchAdmissionArchitecture architecture = PatchAdmissionArchitecture::Unknown;
    bool operator==(const PatchAdmissionSession&) const = default;
};

struct PatchAdmissionSpan {
    uintptr_t address = 0;
    size_t size = 0;
    bool operator==(const PatchAdmissionSpan&) const = default;
};

struct PatchAdmissionModule {
    uintptr_t base = 0;
    size_t size = 0;
    bool operator==(const PatchAdmissionModule&) const = default;
};

// The exact VirtualQueryEx fields, not a coalesced region list. Values use the
// Win32 PAGE_*, MEM_* definitions; no Windows/runtime/decoder header is needed.
struct PatchAdmissionMapping {
    uintptr_t base = 0;
    size_t size = 0;
    uintptr_t allocationBase = 0;
    uint32_t allocationProtection = 0;
    uint32_t protection = 0;
    uint32_t state = 0;
    uint32_t type = 0;
    bool operator==(const PatchAdmissionMapping&) const = default;
};

// Entry is the reservation base. Span is the entire owned reservation, not just
// emitted code bytes. Cave instructions and publication safety are NOT proved.
struct PatchAdmissionCave {
    uintptr_t address = 0;
    size_t span = 0;
    bool operator==(const PatchAdmissionCave&) const = default;
};

enum class PatchAdmissionCaveRequirement { OwnedUnpublished, OwnedRetainedImmutable };

// All callbacks are read-only and must operate on the exact held session owned
// by owner, never reopen a PID. owner must retain the handle/pin and callback
// state. modules must enforce the supplied cap before allocating/enumerating.
// read must report the actual transfer count on success. Every false result and
// every true short read is refused. A cave validator must check ownership/lifecycle,
// including its full address/span; executable mappings are also checked here.
struct PatchAdmissionSource {
    std::shared_ptr<void> owner;
    bool (*session)(void*, PatchAdmissionSession&) noexcept = nullptr;
    bool (*modules)(void*, size_t, std::vector<PatchAdmissionModule>&) = nullptr;
    bool (*query)(void*, uintptr_t, PatchAdmissionMapping&) noexcept = nullptr;
    bool (*read)(void*, uintptr_t, void*, size_t, size_t&) noexcept = nullptr;
    bool (*validate_cave)(void*, const PatchAdmissionSession&, const PatchAdmissionCave&,
                          PatchAdmissionCaveRequirement) noexcept = nullptr;
};

struct PatchAdmissionRequest {
    uintptr_t origin = 0;
    std::span<const uint8_t> replacement;
    PatchAdmissionCave cave;
};

enum class PatchAdmissionCode {
    Accepted,
    InvalidSource,
    InvalidRequest,
    SessionUnavailable,
    SessionMismatch,
    UnsupportedArchitecture,
    ReadFailure,
    BoundsExceeded,
    InvalidMapping,
    ChangedMapping,
    MissingModule,
    AmbiguousModule,
    InvalidPeImage,
    MissingFunction,
    OriginNotFunctionStart,
    InvalidRuntimeFunctions,
    AmbiguousRuntimeFunction,
    UnsupportedUnwind,
    UnsupportedBody,
    UnsupportedPatch,
    CaveRefused,
    ChangedMetadata,
    ChangedBytes,
    InvalidStop,
    UnsafeInstructionPointer,
    ResourceFailure,
};

struct PatchAdmissionStatus {
    PatchAdmissionCode code = PatchAdmissionCode::InvalidRequest;
    // Bounded, allocation-free diagnostic text. A refusal sets either a static
    // literal or this buffer (which can name exact RVAs/flags); reason_text()
    // always reads the owning object's own bytes, so a status copied out of a
    // noexcept path never dangles.
    char detail[192] = {};
    const char* literal = "no admission result";
    explicit operator bool() const noexcept { return code == PatchAdmissionCode::Accepted; }
    const char* reason_text() const noexcept { return detail[0] ? detail : literal; }
};

// Offsets enumerate instruction starts and the exclusive function-end sentinel,
// decoded from the actual bytes (not assumed). Variable length: the certified
// function may be any whole-instruction leaf of up to `max_body` bytes.
inline constexpr size_t max_certified_body = 64;

struct PatchAdmissionBoundaries {
    std::vector<uint32_t> offsets;
    bool operator==(const PatchAdmissionBoundaries&) const = default;
};

struct PatchAdmissionPeIdentity {
    PatchAdmissionModule module;
    uint16_t machine = 0;
    uint32_t sizeOfImage = 0;
    uint32_t timeDateStamp = 0;
    uint32_t checksum = 0;
    uint32_t sizeOfHeaders = 0;
    uint32_t ntHeaderOffset = 0;
    uint32_t sectionTableOffset = 0;
    uint16_t sectionCount = 0;
    uint32_t pdataRva = 0;
    uint32_t pdataSize = 0;
    bool operator==(const PatchAdmissionPeIdentity&) const = default;
};

struct PatchAdmissionFunctionIdentity {
    uint32_t beginRva = 0;
    uint32_t endRva = 0;
    uint32_t unwindRva = 0;
    uint32_t pdataEntryIndex = 0;
    uint16_t codeSectionIndex = 0;
    uint16_t pdataSectionIndex = 0;
    uint16_t unwindSectionIndex = 0;
    bool operator==(const PatchAdmissionFunctionIdentity&) const = default;
};

enum class PatchAdmissionKind { MovEaxImmediate, JumpRel32, JumpAbs64 };
enum class PatchAdmissionByteState { Original, Installed };

struct PatchAdmissionCertificateData {
    PatchAdmissionSession session;
    PatchAdmissionPeIdentity pe;
    PatchAdmissionFunctionIdentity functionIdentity;
    PatchAdmissionSpan function;
    PatchAdmissionSpan patch;
    PatchAdmissionKind kind = PatchAdmissionKind::MovEaxImmediate;
    PatchAdmissionCave cave;
    // Exact whole function bytes. Bounded to max_certified_body and never resized
    // after admission, so recheck compares the same length it certified.
    std::vector<uint8_t> originalBody;
    std::vector<uint8_t> installedBody;
    PatchAdmissionBoundaries originalBoundaries;
    PatchAdmissionBoundaries installedBoundaries;
    // Exact loaded header/section table and the exception-directory evidence.
    // Strict admission stores the COMPLETE bounded directory at `pdataRva`.
    // Expert vendor tolerance locates only the entry covering the origin by
    // binary search, so it stores that one entry at `pdataEntryRva` and never
    // trusts or allocates the (possibly vendor-inflated) declared size.
    std::vector<uint8_t> headers;
    std::vector<uint8_t> pdata;
    uint32_t pdataEntryRva = 0;
    std::array<uint8_t, 4> leafUnwind{};
    std::vector<PatchAdmissionMapping> imageMappings;
    std::vector<PatchAdmissionMapping> caveMappings;
    // True when admission accepted a vendor-shaped section table under Expert;
    // recheck must re-inspect with the same tolerance or a valid certificate
    // would fail its own metadata comparison.
    bool vendorTolerant = false;
};

struct PatchAdmissionThread {
    uint32_t tid = 0;
    uintptr_t rip = 0;
    bool ripKnown = false;
};

// The caller must supply this only inside its exact-session stopped barrier,
// with the COMPLETE thread set and validated x64 control contexts. This module
// does not acquire a debugger, stop threads, mutate contexts, or certify a stop.
struct PatchAdmissionStoppedView {
    std::shared_ptr<void> sessionOwner;
    uint32_t pid = 0;
    uint64_t sessionID = 0;
    bool complete = false;
    std::vector<PatchAdmissionThread> threads;
};

class PatchAdmissionCertificate;
struct PatchAdmissionResult {
    PatchAdmissionStatus status;
    std::shared_ptr<const PatchAdmissionCertificate> certificate;
    explicit operator bool() const noexcept { return static_cast<bool>(status) && certificate != nullptr; }
};

// Pure independent byte grammar: exactly one unprefixed B8 imm32 and C3, with a
// complete linear body. Output is unchanged on refusal; no encoder lengths/AOBs.
PatchAdmissionStatus verify_patch_admission_body(std::span<const uint8_t> body,
                                                PatchAdmissionBoundaries& output) noexcept;

// Read-only preparation, not authority to publish. Requires a unique validated
// AMD64 RUNTIME_FUNCTION covering the entire supported body and leaf unwind.
// Used ranges must fit both virtual and initialized raw section extents.
// `expertVendorPe` relaxes only the cosmetic section-table layout checks for a
// vendor-shaped image; the origin/pdata/unwind still need unique initialized
// section provenance, and every mapping/byte/undo gate is unchanged.
PatchAdmissionResult admit_patch(const PatchAdmissionSource& source,
                                 const PatchAdmissionRequest& request,
                                 bool expertVendorPe = false) noexcept;

class PatchAdmissionCertificate {
public:
    const PatchAdmissionCertificateData& data() const noexcept { return data_; }
    std::shared_ptr<void> session_owner() const noexcept { return source_.owner; }

private:
    friend PatchAdmissionResult admit_patch(const PatchAdmissionSource&, const PatchAdmissionRequest&, bool) noexcept;
    friend PatchAdmissionStatus recheck_patch_admission(const PatchAdmissionCertificate&,
        const PatchAdmissionStoppedView&, PatchAdmissionByteState) noexcept;
    PatchAdmissionCertificate(PatchAdmissionSource source, PatchAdmissionCertificateData data);
    PatchAdmissionSource source_;
    PatchAdmissionCertificateData data_;
};

// Call immediately before apply (Original) or undo (Installed), still under the
// same barrier. Revalidates the pinned session, PE evidence, exact six-byte state,
// all captured mappings, cave ownership, and RIPs in BOTH boundary enumerations.
// Original-state RIPs in an unpublished cave are refused. Installed-state undo
// permits cave RIPs only with retained immutable ownership: entry-only undo must
// NOT mutate/free the cave. Success proves no writes/cache flush/permission or
// lifetime work; caller owns transaction rollback and publication integration.
PatchAdmissionStatus recheck_patch_admission(const PatchAdmissionCertificate& certificate,
    const PatchAdmissionStoppedView& stopped, PatchAdmissionByteState expectedState) noexcept;

} // namespace hx
