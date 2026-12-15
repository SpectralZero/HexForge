#include "leaf_cave.hpp"

#include <algorithm>
#include <cstring>
#include <new>
#include <utility>

namespace hx {
namespace {

static_assert(sizeof(uintptr_t) == 8, "Leaf cave admission requires native x64.");
constexpr uintptr_t kUserEnd = uintptr_t{1} << 47;
constexpr uint32_t kCommit = 0x1000;
constexpr uint32_t kImage = 0x1000000;
constexpr uint32_t kPrivate = 0x20000;
constexpr uint32_t kMapped = 0x40000;
constexpr uint32_t kCode = 0x20;
constexpr uint32_t kData = 0x40;
constexpr uint32_t kDiscardable = 0x02000000;
constexpr uint32_t kExecute = 0x20000000;
constexpr uint32_t kRead = 0x40000000;
constexpr uint32_t kWrite = 0x80000000;

PatchAdmissionStatus good() noexcept { return {PatchAdmissionCode::Accepted, {}, "accepted"}; }
PatchAdmissionStatus bad(PatchAdmissionCode code, const char* text) noexcept { return {code, {}, text}; }

bool end_of(uintptr_t address, size_t size, uintptr_t& end) noexcept {
    if (!address || address >= kUserEnd || !size || size > kUserEnd - address) return false;
    end = address + size;
    return true;
}

bool overlaps(uintptr_t a, size_t na, uintptr_t b, size_t nb) noexcept {
    uintptr_t ea = 0, eb = 0;
    return end_of(a, na, ea) && end_of(b, nb, eb) && a < eb && b < ea;
}

uint32_t u32(const uint8_t* p) noexcept {
    return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
}
uint64_t u64(const uint8_t* p) noexcept { return u32(p) | (uint64_t{u32(p + 4)} << 32); }

bool same_owner(const std::shared_ptr<void>& a, const std::shared_ptr<void>& b) noexcept {
    return a && b && a.get() == b.get() && !a.owner_before(b) && !b.owner_before(a);
}

bool relative(uintptr_t instruction, const uint8_t* bytes, uintptr_t& target) noexcept {
    uintptr_t after = 0;
    if (!end_of(instruction, 5, after)) return false;
    const uint32_t raw = u32(bytes + 1);
    const int64_t displacement = raw < 0x80000000u ? int64_t{raw} : int64_t{raw} - (int64_t{1} << 32);
    if (displacement < 0) {
        const uintptr_t distance = static_cast<uintptr_t>(-displacement);
        if (distance >= after) return false;
        target = after - distance;
    } else {
        const uintptr_t distance = static_cast<uintptr_t>(displacement);
        if (distance >= kUserEnd - after) return false;
        target = after + distance;
    }
    return target && target < kUserEnd;
}

PatchAdmissionStatus session_ok(const PatchAdmissionSource& source, const PatchAdmissionSession& expected) noexcept {
    if (!source.owner || !source.session || !source.read || !source.query || !source.modules || !source.validate_cave)
        return bad(PatchAdmissionCode::InvalidSource, "complete held read-only leaf source required");
    PatchAdmissionSession current;
    if (!source.session(source.owner.get(), current) || !current.running || !current.pid || !current.id)
        return bad(PatchAdmissionCode::SessionUnavailable, "leaf plan held session is not confirmed running");
    if (current.pid != expected.pid || current.id != expected.id)
        return bad(PatchAdmissionCode::SessionMismatch, "leaf plan held PID/session changed");
    if (current.architecture != PatchAdmissionArchitecture::X64)
        return bad(PatchAdmissionCode::UnsupportedArchitecture, "leaf plan requires confirmed x64");
    return good();
}

PatchAdmissionStatus read_exact(const PatchAdmissionSource& source, uintptr_t address, void* out, size_t size) noexcept {
    uintptr_t end = 0;
    if (!out || !end_of(address, size, end)) return bad(PatchAdmissionCode::BoundsExceeded, "leaf read span is invalid");
    size_t actual = 0;
    if (!source.read(source.owner.get(), address, out, size, actual) || actual != size)
        return bad(PatchAdmissionCode::ReadFailure, "leaf prerequisite read was not complete and exact");
    return good();
}

bool readable(uint32_t protect) noexcept {
    if (protect & 0x100) return false;
    switch (protect & 0xff) {
    case 2: case 4: case 8: case 0x20: case 0x40: case 0x80: return true;
    default: return false;
    }
}

bool executable(uint32_t protect) noexcept {
    return readable(protect) && ((protect & 0xff) == 0x20 || (protect & 0xff) == 0x40 || (protect & 0xff) == 0x80);
}

PatchAdmissionStatus image_access(const PatchAdmissionCertificateData& original, uint32_t rva,
                                 size_t size, bool code) noexcept {
    if (!size || rva >= original.pe.module.size || size > original.pe.module.size - rva)
        return bad(PatchAdmissionCode::InvalidPeImage, "leaf prerequisite RVA is outside the certified image");
    const uintptr_t address = original.pe.module.base + rva;
    const uintptr_t end = address + size;
    auto it = std::upper_bound(original.imageMappings.begin(), original.imageMappings.end(), address,
        [](uintptr_t at, const PatchAdmissionMapping& mapping) { return at < mapping.base; });
    if (it == original.imageMappings.begin()) return bad(PatchAdmissionCode::InvalidMapping, "leaf image mapping is absent");
    --it;
    for (uintptr_t cursor = address; cursor < end; ++it) {
        if (it == original.imageMappings.end() || it->base > cursor || cursor >= it->base + it->size ||
            it->state != kCommit || !readable(it->protection) || (code && !executable(it->protection)))
            return bad(PatchAdmissionCode::InvalidMapping, "leaf code/metadata is not committed readable/executable as required");
        cursor = (std::min)(end, it->base + it->size);
    }
    return good();
}

PatchAdmissionStatus bounded_original(const LeafCaveCertificateData& plan) noexcept {
    if (!plan.original) return bad(PatchAdmissionCode::InvalidRequest, "sealed original patch certificate required");
    const auto& original = plan.original->data();
    uintptr_t end = 0, target = 0;
    // Strict admission stores the complete exception directory; Expert vendor
    // tolerance stores only the origin's entry at its own RVA.
    const bool pdataEvidence = original.vendorTolerant
        ? (!original.pdata.empty() && original.pdata.size() == size_t{12} &&
           original.pdataEntryRva == original.pe.pdataRva +
               size_t{original.functionIdentity.pdataEntryIndex} * 12)
        : (!original.pdata.empty() && original.pdata.size() == original.pe.pdataSize &&
           original.pe.pdataSize % 12 == 0 &&
           original.pdata.size() / 12 <= patch_admission_limits::max_runtime_functions);
    if (original.kind != PatchAdmissionKind::JumpRel32 || original.cave != plan.cave ||
        original.function.size != 6 || original.patch.size != 5 || original.patch.address != original.function.address ||
        original.originalBody[0] != 0xb8 || original.originalBody[5] != 0xc3 || original.installedBody[0] != 0xe9 ||
        original.installedBody[5] != 0xc3 || !relative(original.patch.address, original.installedBody.data(), target) ||
        target != plan.cave.address)
        return bad(PatchAdmissionCode::InvalidRequest, "leaf plan must bind the original verified E9 entry and unchanged ret");
    if (!end_of(original.pe.module.base, original.pe.module.size, end) ||
        original.pe.module.size > patch_admission_limits::max_image_size ||
        !end_of(plan.cave.address, plan.cave.span, end) || plan.cave.span > patch_admission_limits::max_cave_size ||
        original.headers.empty() || original.headers.size() > patch_admission_limits::max_headers ||
        original.headers.size() != original.pe.sizeOfHeaders || !original.pe.sectionCount ||
        original.pe.sectionCount > patch_admission_limits::max_sections ||
        original.pe.sectionTableOffset > original.headers.size() ||
        original.pe.sectionCount * size_t{40} > original.headers.size() - original.pe.sectionTableOffset ||
        !pdataEvidence ||
        original.imageMappings.empty() || original.imageMappings.size() > patch_admission_limits::max_mappings ||
        original.caveMappings.empty() || original.caveMappings.size() > patch_admission_limits::max_mappings)
        return bad(PatchAdmissionCode::BoundsExceeded, "leaf original evidence or reservation exceeds its explicit bounds");
    return good();
}

PatchAdmissionStatus decode_plan(LeafCaveCertificateData& plan) noexcept {
    auto status = bounded_original(plan);
    if (!status) return status;
    const auto& original = plan.original->data();
    plan.continuation = original.patch.address + 5;
    plan.callee = plan.context = 0;
    const auto* code = plan.code.data();
    uintptr_t target = 0;
    if (plan.codeSize == 6 && code[0] == 0xb8 && code[5] == 0xc3) {
        plan.kind = LeafCaveKind::ReturnImmediate;
        plan.boundaries = {0, 5, 6, 0, 0}; plan.boundaryCount = 3;
    } else if (plan.codeSize == 10 && code[0] == 0xb8 && code[5] == 0xe9 &&
               relative(plan.cave.address + 5, code + 5, target) && target == plan.continuation) {
        plan.kind = LeafCaveKind::ContinueImmediate;
        plan.boundaries = {0, 5, 10, 0, 0}; plan.boundaryCount = 3;
    } else if (plan.codeSize == 25 && code[0] == 0x48 && code[1] == 0xb9 && code[10] == 0xe8 &&
               code[15] == 0xb8 && code[20] == 0xe9 &&
               relative(plan.cave.address + 10, code + 10, plan.callee) &&
               relative(plan.cave.address + 20, code + 20, target) && target == plan.continuation) {
        plan.context = static_cast<uintptr_t>(u64(code + 2));
        plan.kind = LeafCaveKind::PollAndContinue;
        plan.boundaries = {0, 10, 15, 20, 25}; plan.boundaryCount = 5;
    } else return bad(PatchAdmissionCode::UnsupportedBody, "only the complete exact 6/10/25-byte leaf cave forms are supported");
    if (plan.codeSize > plan.cave.span)
        return bad(PatchAdmissionCode::BoundsExceeded, "leaf used code exceeds its owned reservation");
    return good();
}

uint32_t section_flags(const PatchAdmissionCertificateData& original, uint16_t index) noexcept {
    return u32(original.headers.data() + original.pe.sectionTableOffset + index * size_t{40} + 36);
}

bool section_for(const PatchAdmissionCertificateData& original, uint32_t rva, size_t size, uint16_t& index) noexcept {
    size_t lo = 0, hi = original.pe.sectionCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (u32(original.headers.data() + original.pe.sectionTableOffset + mid * 40 + 12) <= rva) lo = mid + 1;
        else hi = mid;
    }
    if (!lo || !size || rva >= original.pe.module.size || size > original.pe.module.size - rva) return false;
    const auto* section = original.headers.data() + original.pe.sectionTableOffset + (--lo) * 40;
    const uint32_t offset = rva - u32(section + 12);
    const uint32_t virtualSize = u32(section + 8), rawSize = u32(section + 16);
    if (offset >= virtualSize || size > virtualSize - offset || offset >= rawSize || size > rawSize - offset) return false;
    index = static_cast<uint16_t>(lo);
    return true;
}

bool code_section(uint32_t flags) noexcept {
    return (flags & (kCode | kExecute | kRead)) == (kCode | kExecute | kRead) && !(flags & kDiscardable);
}
bool metadata_section(uint32_t flags) noexcept {
    return (flags & (kData | kRead)) == (kData | kRead) && !(flags & (kExecute | kWrite | kDiscardable));
}

PatchAdmissionStatus bind_callee(const PatchAdmissionSource& source, LeafCaveCertificateData& plan) noexcept {
    if (plan.kind != LeafCaveKind::PollAndContinue) return good();
    const auto& original = plan.original->data();
    const auto& image = original.pe.module;
    if (plan.callee < image.base || plan.callee - image.base >= image.size ||
        kLeafPollBody.size() > image.size - (plan.callee - image.base))
        return bad(PatchAdmissionCode::UnsupportedBody, "leaf poll callee must be in the same certified PE image");
    const uint32_t calleeRva = static_cast<uint32_t>(plan.callee - image.base);
    uint16_t pdataSection = 0;
    if (!section_for(original, original.pe.pdataRva, 12, pdataSection) ||
        !metadata_section(section_flags(original, pdataSection)))
        return bad(PatchAdmissionCode::InvalidRuntimeFunctions, "leaf poll pdata lacks initialized read-only section provenance");
    uint32_t previousBegin = 0, previousEnd = 0;
    bool found = false, interior = false;
    if (!original.vendorTolerant) {
        for (size_t i = 0; i < original.pdata.size() / 12; ++i) {
            const auto* entry = original.pdata.data() + i * 12;
            const uint32_t begin = u32(entry), end = u32(entry + 4), unwind = u32(entry + 8);
            uint16_t codeSection = 0, unwindSection = 0;
            if (!begin || begin >= end || !unwind || (unwind & 3) ||
                !section_for(original, begin, size_t{end} - begin, codeSection) || !code_section(section_flags(original, codeSection)) ||
                !section_for(original, unwind, 4, unwindSection) || !metadata_section(section_flags(original, unwindSection)))
                return bad(PatchAdmissionCode::InvalidRuntimeFunctions, "leaf poll function table contains invalid ranges/unwind/sections");
            if (i && begin < previousBegin) return bad(PatchAdmissionCode::InvalidRuntimeFunctions, "leaf poll pdata is unsorted");
            if (i && begin < previousEnd) return bad(PatchAdmissionCode::AmbiguousRuntimeFunction, "leaf poll pdata is overlapping/ambiguous");
            previousBegin = begin; previousEnd = end;
            if (calleeRva > begin && calleeRva < end) interior = true;
            if (begin != calleeRva) continue;
            if (found) return bad(PatchAdmissionCode::AmbiguousRuntimeFunction, "leaf poll has multiple pdata origins");
            if (end - begin != kLeafPollBody.size()) return bad(PatchAdmissionCode::UnsupportedBody, "callee must be the COMPLETE nineteen-byte leaf poll function");
            plan.calleeIdentity = {begin, end, unwind, static_cast<uint32_t>(i), codeSection, pdataSection, unwindSection};
            found = true;
        }
    } else {
        // Expert certificate: only the origin's entry is stored in the sealed
        // evidence. Locate the callee entry with the same bounded binary search
        // admission used (clamped to the real .pdata bytes) and verify only it.
        const auto* section = original.headers.data() + original.pe.sectionTableOffset + pdataSection * size_t{40};
        uint64_t available = u32(section + 8) - (original.pe.pdataRva - u32(section + 12));
        if (original.pe.module.size > original.pe.pdataRva)
            available = (std::min)(available, uint64_t{original.pe.module.size - original.pe.pdataRva});
        available = (std::min)(available, uint64_t{original.pe.pdataSize});
        const uint64_t entryCount = available / 12;
        if (!entryCount) return bad(PatchAdmissionCode::MissingFunction, "leaf poll pdata has no complete entry");
        auto read_entry = [&](uint64_t index, std::array<uint8_t, 12>& out) {
            const uint32_t rva = original.pe.pdataRva + static_cast<uint32_t>(index * 12);
            return read_exact(source, original.pe.module.base + rva, out.data(), out.size());
        };
        uint64_t lo = 0, hi = entryCount;
        std::array<uint8_t, 12> probe{};
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2;
            auto status = read_entry(mid, probe);
            if (!status) return status;
            if (u32(probe.data()) < calleeRva) lo = mid + 1;
            else hi = mid;
        }
        if (lo == entryCount)
            return bad(PatchAdmissionCode::MissingFunction, "leaf poll CALL does not target a RUNTIME_FUNCTION BeginAddress");
        auto status = read_entry(lo, probe);
        if (!status) return status;
        if (u32(probe.data()) != calleeRva) {
            if (lo) {
                std::array<uint8_t, 12> previous{};
                status = read_entry(lo - 1, previous);
                if (!status) return status;
                interior = calleeRva > u32(previous.data()) && calleeRva < u32(previous.data() + 4);
            }
            return bad(interior ? PatchAdmissionCode::OriginNotFunctionStart : PatchAdmissionCode::MissingFunction,
                       "leaf poll CALL does not target a unique pdata BeginAddress");
        }
        if (lo) {
            std::array<uint8_t, 12> previous{};
            status = read_entry(lo - 1, previous);
            if (!status) return status;
            if (u32(previous.data()) == calleeRva)
                return bad(PatchAdmissionCode::AmbiguousRuntimeFunction, "leaf poll has multiple pdata origins");
        }
        if (lo + 1 < entryCount) {
            std::array<uint8_t, 12> next{};
            status = read_entry(lo + 1, next);
            if (!status) return status;
            if (u32(next.data()) == calleeRva)
                return bad(PatchAdmissionCode::AmbiguousRuntimeFunction, "leaf poll has multiple pdata origins");
        }
        const uint32_t begin = u32(probe.data()), end = u32(probe.data() + 4), unwind = u32(probe.data() + 8);
        uint16_t codeSection = 0, unwindSection = 0;
        if (!begin || begin >= end || !unwind || (unwind & 3) ||
            !section_for(original, begin, size_t{end} - begin, codeSection) || !code_section(section_flags(original, codeSection)) ||
            !section_for(original, unwind, 4, unwindSection) || !metadata_section(section_flags(original, unwindSection)))
            return bad(PatchAdmissionCode::InvalidRuntimeFunctions, "leaf poll function table contains invalid ranges/unwind/sections");
        if (end - begin != kLeafPollBody.size())
            return bad(PatchAdmissionCode::UnsupportedBody, "callee must be the COMPLETE nineteen-byte leaf poll function");
        plan.calleeIdentity = {begin, end, unwind, static_cast<uint32_t>(lo), codeSection, pdataSection, unwindSection};
        found = true;
    }
    if (!found) return bad(interior ? PatchAdmissionCode::OriginNotFunctionStart : PatchAdmissionCode::MissingFunction,
                           "leaf poll CALL does not target a unique pdata BeginAddress");
    return good();
}

PatchAdmissionStatus mappings_match(const PatchAdmissionSource& source,
                                   const std::vector<PatchAdmissionMapping>& expected) noexcept {
    for (const auto& mapping : expected) {
        PatchAdmissionMapping current;
        if (!source.query(source.owner.get(), mapping.base, current)) return bad(PatchAdmissionCode::ReadFailure, "leaf mapping query failed");
        if (current != mapping) return bad(PatchAdmissionCode::ChangedMapping, "leaf prerequisite mapping changed");
    }
    return good();
}

PatchAdmissionStatus metadata_matches(const PatchAdmissionSource& source, const LeafCaveCertificateData& plan) {
    const auto& original = plan.original->data();
    std::vector<PatchAdmissionModule> modules;
    if (!source.modules(source.owner.get(), patch_admission_limits::max_modules, modules))
        return bad(PatchAdmissionCode::ReadFailure, "leaf module enumeration failed");
    if (modules.size() > patch_admission_limits::max_modules) return bad(PatchAdmissionCode::BoundsExceeded, "leaf module count exceeds bound");
    size_t matches = 0;
    for (const auto& module : modules) {
        uintptr_t end = 0;
        if (module.size > patch_admission_limits::max_image_size || !end_of(module.base, module.size, end))
            return bad(PatchAdmissionCode::BoundsExceeded, "leaf module range is invalid");
        if (original.patch.address >= module.base && original.patch.address < end) {
            if (module != original.pe.module) return bad(PatchAdmissionCode::ChangedMetadata, "leaf original module identity changed");
            ++matches;
        }
    }
    if (matches != 1) return bad(matches ? PatchAdmissionCode::AmbiguousModule : PatchAdmissionCode::MissingModule,
                                  "leaf image no longer has a unique checked module binding");
    auto status = mappings_match(source, original.imageMappings);
    if (!status) return status;
    status = mappings_match(source, original.caveMappings);
    if (!status) return status;
    std::vector<uint8_t> bytes(original.headers.size());
    status = read_exact(source, original.pe.module.base, bytes.data(), bytes.size());
    if (!status) return status;
    if (bytes != original.headers) return bad(PatchAdmissionCode::ChangedMetadata, "leaf full PE headers/sections changed");
    bytes.resize(original.pdata.size());
    status = read_exact(source, original.pe.module.base + original.pdataEntryRva, bytes.data(), bytes.size());
    if (!status) return status;
    if (bytes != original.pdata) return bad(PatchAdmissionCode::ChangedBytes, "leaf exception-directory evidence changed");
    std::array<uint8_t, 4> unwind{};
    status = image_access(original, original.functionIdentity.unwindRva, unwind.size(), false);
    if (!status) return status;
    status = read_exact(source, original.pe.module.base + original.functionIdentity.unwindRva, unwind.data(), unwind.size());
    if (!status) return status;
    if (unwind != original.leafUnwind) return bad(PatchAdmissionCode::ChangedMetadata, "leaf original unwind changed");
    uint8_t continuation = 0;
    status = read_exact(source, plan.continuation, &continuation, 1);
    if (!status) return status;
    return continuation == 0xc3 ? good() : bad(PatchAdmissionCode::ChangedBytes, "leaf unchanged ret continuation changed");
}

PatchAdmissionStatus context_maps(const PatchAdmissionSource& source, const LeafCaveCertificateData& plan,
                                 std::vector<PatchAdmissionMapping>& result) {
    uintptr_t end = 0;
    if ((plan.context & 7) || !end_of(plan.context, 16, end))
        return bad(PatchAdmissionCode::BoundsExceeded, "leaf poll needs an aligned bounded sixteen-byte context");
    const auto& original = plan.original->data();
    if (overlaps(plan.context, 16, plan.cave.address, plan.cave.span) ||
        overlaps(plan.context, 16, original.function.address, original.function.size) ||
        overlaps(plan.context, 16, plan.callee, kLeafPollBody.size()))
        return bad(PatchAdmissionCode::InvalidMapping, "leaf poll mutable context aliases cave/code");
    if (overlaps(plan.context, 16, original.pe.module.base, original.pe.module.size)) {
        uint16_t index = 0;
        if (plan.context < original.pe.module.base ||
            !section_for(original, static_cast<uint32_t>(plan.context - original.pe.module.base), 16, index) ||
            (section_flags(original, index) & (kData | kRead | kWrite)) != (kData | kRead | kWrite) ||
            (section_flags(original, index) & (kCode | kExecute | kDiscardable)))
            return bad(PatchAdmissionCode::InvalidMapping, "image context must have initialized writable non-code data provenance");
    }
    std::vector<PatchAdmissionMapping> mappings;
    uintptr_t allocation = 0;
    for (uintptr_t cursor = plan.context; cursor < end;) {
        if (mappings.size() == patch_admission_limits::max_mappings)
            return bad(PatchAdmissionCode::BoundsExceeded, "leaf context mapping scan exceeds bound");
        PatchAdmissionMapping mapping;
        uintptr_t next = 0;
        if (!source.query(source.owner.get(), cursor, mapping)) return bad(PatchAdmissionCode::ReadFailure, "leaf context query failed");
        const uint32_t access = mapping.protection & 0xff;
        if (!end_of(mapping.base, mapping.size, next) || mapping.base > cursor || next <= cursor ||
            !mapping.allocationBase || mapping.allocationBase > mapping.base || mapping.state != kCommit ||
            !readable(mapping.protection) || (access != 4 && access != 8) ||
            (mapping.type != kPrivate && mapping.type != kMapped && mapping.type != kImage) ||
            (mapping.type == kImage && mapping.allocationBase != original.pe.module.base) ||
            (allocation && mapping.allocationBase != allocation))
            return bad(PatchAdmissionCode::InvalidMapping, "leaf context must be one committed readable/writable NX data allocation");
        allocation = mapping.allocationBase;
        mappings.push_back(mapping);
        cursor = (std::min)(end, next);
    }
    result = std::move(mappings);
    return good();
}

PatchAdmissionStatus ownership(const PatchAdmissionSource& source, const LeafCaveCertificateData& plan, bool initial) noexcept {
    const auto& session = plan.original->data().session;
    if (source.validate_cave(source.owner.get(), session, plan.cave, PatchAdmissionCaveRequirement::OwnedUnpublished)) return good();
    if (!initial && source.validate_cave(source.owner.get(), session, plan.cave, PatchAdmissionCaveRequirement::OwnedRetainedImmutable)) return good();
    return bad(PatchAdmissionCode::CaveRefused, "leaf cave actual exact-session full-span ownership/lifecycle is unavailable");
}

PatchAdmissionStatus verify_current(const PatchAdmissionSource& source, LeafCaveCertificateData& plan,
                                   bool initial, bool captureContext) {
    auto status = session_ok(source, plan.original->data().session);
    if (!status) return status;
    status = ownership(source, plan, initial);
    if (!status) return status;
    // Two complete passes bind metadata, callee and mappings to the held view.
    // Mutable context values are checked only for complete readability, not equality.
    for (size_t pass = 0; pass < 2; ++pass) {
        status = metadata_matches(source, plan);
        if (!status) return status;
        if (plan.kind == LeafCaveKind::PollAndContinue) {
            const auto& original = plan.original->data();
            std::array<uint8_t, 19> body{};
            std::array<uint8_t, 4> unwind{};
            status = image_access(original, plan.calleeIdentity.beginRva, body.size(), true);
            if (!status) return status;
            status = read_exact(source, plan.callee, body.data(), body.size());
            if (!status) return status;
            if (body != kLeafPollBody) return bad(PatchAdmissionCode::ChangedBytes, "callee is not the entire exact leaf-poll body");
            // JNE's independent signed target is the PAUSE start at +5.
            if (body[11] != 0x75 || int{13} + (int{body[12]} - 256) != 5)
                return bad(PatchAdmissionCode::UnsupportedBody, "leaf poll loop branch is not a supported boundary");
            status = image_access(original, plan.calleeIdentity.unwindRva, unwind.size(), false);
            if (!status) return status;
            status = read_exact(source, original.pe.module.base + plan.calleeIdentity.unwindRva, unwind.data(), unwind.size());
            if (!status) return status;
            if (unwind != std::array<uint8_t, 4>{1, 0, 0, 0}) return bad(PatchAdmissionCode::UnsupportedUnwind, "callee needs flag-free zero-prologue version-one leaf unwind");
            std::vector<PatchAdmissionMapping> mappings;
            status = context_maps(source, plan, mappings);
            if (!status) return status;
            if (captureContext && pass == 0) plan.contextMappings = std::move(mappings);
            else if (mappings != plan.contextMappings) return bad(PatchAdmissionCode::ChangedMapping, "leaf mutable-context mapping changed");
            std::array<uint8_t, 16> values{};
            status = read_exact(source, plan.context, values.data(), values.size());
            if (!status) return status;
            plan.calleeBody = body; plan.calleeUnwind = unwind;
        }
        status = mappings_match(source, plan.original->data().imageMappings);
        if (!status) return status;
        status = mappings_match(source, plan.original->data().caveMappings);
        if (!status) return status;
        status = ownership(source, plan, initial);
        if (!status) return status;
        status = session_ok(source, plan.original->data().session);
        if (!status) return status;
    }
    return good();
}

} // namespace

LeafCaveCertificate::LeafCaveCertificate(PatchAdmissionSource source, LeafCaveCertificateData data)
    : source_(std::move(source)), data_(std::move(data)) {}

LeafCaveAdmissionResult admit_leaf_cave(const PatchAdmissionSource& input,
    std::shared_ptr<const PatchAdmissionCertificate> original, PatchAdmissionCave cave,
    std::span<const uint8_t> code) noexcept {
    try {
        const PatchAdmissionSource source = input; // Freeze callback/context ownership before any callback.
        if (!original || !same_owner(source.owner, original->session_owner()))
            return {bad(PatchAdmissionCode::SessionMismatch, "leaf plan must use the original held source owner"), {}};
        if (code.size() != 6 && code.size() != 10 && code.size() != 25)
            return {bad(PatchAdmissionCode::UnsupportedBody, "leaf plan exact used extent must be six, ten or twenty-five bytes"), {}};
        LeafCaveCertificateData plan;
        plan.original = std::move(original); plan.cave = cave; plan.codeSize = static_cast<uint8_t>(code.size());
        std::copy(code.begin(), code.end(), plan.code.begin());
        auto status = decode_plan(plan);
        if (!status) return {status, {}};
        status = bind_callee(source, plan);
        if (!status) return {status, {}};
        status = verify_current(source, plan, true, true);
        if (!status) return {status, {}};
        return {good(), std::shared_ptr<const LeafCaveCertificate>(new LeafCaveCertificate(source, std::move(plan)))};
    } catch (const std::bad_alloc&) {
        return {bad(PatchAdmissionCode::ResourceFailure, "leaf read-only admission allocation failed"), {}};
    } catch (...) {
        return {bad(PatchAdmissionCode::ReadFailure, "leaf read-only source threw during admission"), {}};
    }
}

PatchAdmissionStatus recheck_leaf_cave(const LeafCaveCertificate& certificate) noexcept {
    try {
        auto plan = certificate.data_;
        auto status = decode_plan(plan);
        if (!status) return status;
        status = bind_callee(certificate.source_, plan);
        if (!status) return status;
        return verify_current(certificate.source_, plan, false, false);
    } catch (const std::bad_alloc&) {
        return bad(PatchAdmissionCode::ResourceFailure, "leaf read-only recheck allocation failed");
    } catch (...) {
        return bad(PatchAdmissionCode::ReadFailure, "leaf read-only source threw during recheck");
    }
}

} // namespace hx
