#include "patch_admission.hpp"
#include <Zydis/Zydis.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace hx {
namespace {

static_assert(sizeof(uintptr_t) == 8, "Restricted patch admission requires a native x64 build.");

constexpr uintptr_t kUserEnd = uintptr_t{1} << 47;
constexpr uint32_t kCommit = 0x1000;
constexpr uint32_t kReserve = 0x2000;
constexpr uint32_t kImage = 0x1000000;
constexpr uint32_t kPrivate = 0x20000;
constexpr uint32_t kGuard = 0x100;
constexpr uint32_t kCode = 0x20;
constexpr uint32_t kInitializedData = 0x40;
constexpr uint32_t kDiscardable = 0x02000000;
constexpr uint32_t kExecute = 0x20000000;
constexpr uint32_t kRead = 0x40000000;
constexpr uint32_t kWrite = 0x80000000;
constexpr size_t kDosSize = 64;
constexpr size_t kNtPrefixSize = 24;
constexpr size_t kOptionalSize = 240;
constexpr size_t kSectionSize = 40;
constexpr size_t kRuntimeFunctionSize = 12;

PatchAdmissionStatus accepted() noexcept { return {PatchAdmissionCode::Accepted, {}, "accepted"}; }
PatchAdmissionStatus refuse(PatchAdmissionCode code, const char* reason) noexcept {
    return {code, {}, reason};
}

// Bounds/identity refusals name the field and the actual value, so a vendor
// image report is actionable instead of just "exceeds bound". The text lands in
// the status' own buffer (no allocation on this noexcept path).
PatchAdmissionStatus refuse_detail(PatchAdmissionCode code, const char* format, ...) noexcept {
    PatchAdmissionStatus status;
    status.code = code;
    va_list args;
    va_start(args, format);
    std::vsnprintf(status.detail, sizeof status.detail, format, args);
    va_end(args);
    return status;
}

bool range_end(uintptr_t address, size_t size, uintptr_t& end) noexcept {
    if (!address || address >= kUserEnd || !size || size > kUserEnd - address) return false;
    end = address + size;
    return true;
}

bool rva_fits(uint32_t rva, size_t size, size_t imageSize) noexcept {
    return size != 0 && rva < imageSize && size <= imageSize - rva;
}

bool power_of_two(uint32_t value) noexcept { return value && !(value & (value - 1)); }

uint16_t u16(const uint8_t* bytes) noexcept {
    return static_cast<uint16_t>(bytes[0] | (uint16_t{bytes[1]} << 8));
}

uint32_t u32(const uint8_t* bytes) noexcept {
    return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) |
           (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24);
}

uint64_t u64(const uint8_t* bytes) noexcept { return u32(bytes) | (uint64_t{u32(bytes + 4)} << 32); }

bool valid_protection(uint32_t protection) noexcept {
    switch (protection & 0xff) {
    case 0x01: case 0x02: case 0x04: case 0x08:
    case 0x10: case 0x20: case 0x40: case 0x80: return true;
    default: return false;
    }
}

bool readable(uint32_t protection) noexcept {
    if (protection & kGuard) return false;
    switch (protection & 0xff) {
    case 0x02: case 0x04: case 0x08: case 0x20: case 0x40: case 0x80: return true;
    default: return false;
    }
}

bool executable(uint32_t protection) noexcept {
    return readable(protection) && ((protection & 0xff) == 0x20 ||
           (protection & 0xff) == 0x40 || (protection & 0xff) == 0x80);
}

PatchAdmissionStatus check_session(const PatchAdmissionSource& source,
                                  const PatchAdmissionSession* expected,
                                  PatchAdmissionSession& session) noexcept {
    if (!source.owner || !source.session || !source.modules || !source.query || !source.read)
        return refuse(PatchAdmissionCode::InvalidSource, "complete pinned read-only source required");
    if (!source.session(source.owner.get(), session) || !session.running || !session.pid || !session.id)
        return refuse(PatchAdmissionCode::SessionUnavailable, "held session is not confirmed running");
    if (expected && (session.pid != expected->pid || session.id != expected->id))
        return refuse(PatchAdmissionCode::SessionMismatch, "held PID/session changed");
    if (session.architecture != PatchAdmissionArchitecture::X64)
        return refuse(PatchAdmissionCode::UnsupportedArchitecture, "confirmed x64 session required");
    return accepted();
}

PatchAdmissionStatus select_module(const PatchAdmissionSource& source, uintptr_t origin,
                                  PatchAdmissionModule& selected) {
    std::vector<PatchAdmissionModule> modules;
    if (!source.modules(source.owner.get(), patch_admission_limits::max_modules, modules))
        return refuse(PatchAdmissionCode::ReadFailure, "bounded module enumeration failed");
    if (modules.size() > patch_admission_limits::max_modules)
        return refuse(PatchAdmissionCode::BoundsExceeded, "module count exceeds bound");
    bool found = false;
    for (const auto& module : modules) {
        uintptr_t end = 0;
        if (module.size > patch_admission_limits::max_image_size || !range_end(module.base, module.size, end))
            return refuse(PatchAdmissionCode::BoundsExceeded, "invalid module address/size");
        if (origin < module.base || origin >= end) continue;
        if (found) return refuse(PatchAdmissionCode::AmbiguousModule, "overlapping module candidates");
        selected = module;
        found = true;
    }
    return found ? accepted() : refuse(PatchAdmissionCode::MissingModule, "origin is not in an enumerated PE image");
}

PatchAdmissionStatus capture_mappings(const PatchAdmissionSource& source, PatchAdmissionSpan span,
                                     uint32_t type, std::vector<PatchAdmissionMapping>& result) {
    uintptr_t end = 0;
    if (!range_end(span.address, span.size, end))
        return refuse(PatchAdmissionCode::BoundsExceeded, "mapping span wraps or exceeds low canonical user space");
    std::vector<PatchAdmissionMapping> mappings;
    for (uintptr_t address = span.address; address < end;) {
        if (mappings.size() == patch_admission_limits::max_mappings)
            return refuse(PatchAdmissionCode::BoundsExceeded, "mapping scan exceeds bound");
        PatchAdmissionMapping mapping;
        uintptr_t next = 0;
        if (!source.query(source.owner.get(), address, mapping))
            return refuse(PatchAdmissionCode::ReadFailure, "mapping query failed");
        if (!range_end(mapping.base, mapping.size, next) || mapping.base != address || next > end ||
            mapping.allocationBase != span.address || mapping.type != type ||
            !valid_protection(mapping.allocationProtection) ||
            (mapping.state != kCommit && mapping.state != kReserve) ||
            (mapping.state == kCommit && !valid_protection(mapping.protection)) ||
            (mapping.state == kReserve && mapping.protection != 0))
            return refuse(PatchAdmissionCode::InvalidMapping, "mapping identity, coverage or protection is invalid");
        if (type == kPrivate && (mapping.state != kCommit || !executable(mapping.protection)))
            return refuse(PatchAdmissionCode::CaveRefused, "whole owned cave must be committed readable executable memory");
        mappings.push_back(mapping);
        address = next;
    }
    result = std::move(mappings);
    return accepted();
}

PatchAdmissionStatus image_access(const PatchAdmissionCertificateData& data, uint32_t rva,
                                 size_t size, bool code) noexcept {
    if (!rva_fits(rva, size, data.pe.module.size))
        return refuse(PatchAdmissionCode::InvalidPeImage, "image RVA/size is out of bounds");
    const uintptr_t address = data.pe.module.base + rva;
    const uintptr_t end = address + size;
    auto it = std::upper_bound(data.imageMappings.begin(), data.imageMappings.end(), address,
        [](uintptr_t at, const PatchAdmissionMapping& mapping) { return at < mapping.base; });
    if (it == data.imageMappings.begin())
        return refuse(PatchAdmissionCode::InvalidMapping, "image range has no captured mapping");
    --it;
    for (uintptr_t cursor = address; cursor < end; ++it) {
        if (it == data.imageMappings.end() || it->base > cursor || cursor >= it->base + it->size ||
            it->state != kCommit || !readable(it->protection) || (code && !executable(it->protection)))
            return refuse(PatchAdmissionCode::InvalidMapping, "used image range is not committed/readable/executable as required");
        cursor = (std::min)(end, it->base + it->size);
    }
    return accepted();
}

PatchAdmissionStatus exact_read(const PatchAdmissionSource& source, uintptr_t address,
                               void* output, size_t size) noexcept {
    uintptr_t end = 0;
    if (!output || !range_end(address, size, end))
        return refuse(PatchAdmissionCode::BoundsExceeded, "read span wraps or is invalid");
    size_t got = 0;
    if (!source.read(source.owner.get(), address, output, size, got) || got != size)
        return refuse(PatchAdmissionCode::ReadFailure, "read did not report complete exact transfer");
    return accepted();
}

PatchAdmissionStatus image_read(const PatchAdmissionSource& source, const PatchAdmissionCertificateData& data,
                               uint32_t rva, void* output, size_t size, bool code = false) noexcept {
    auto status = image_access(data, rva, size, code);
    return status ? exact_read(source, data.pe.module.base + rva, output, size) : status;
}

struct Section {
    uint32_t rva = 0;
    uint32_t virtualSize = 0;
    uint32_t extent = 0;
    uint32_t flags = 0;
    uint32_t rawAddress = 0;
    uint32_t rawSize = 0;
};

bool code_section(const Section& section) noexcept {
    return (section.flags & (kCode | kExecute | kRead)) == (kCode | kExecute | kRead) &&
           !(section.flags & kDiscardable);
}

bool metadata_section(const Section& section) noexcept {
    return (section.flags & (kInitializedData | kRead)) == (kInitializedData | kRead) &&
           !(section.flags & (kExecute | kWrite | kDiscardable));
}

bool find_section(const std::vector<Section>& sections, uint32_t rva, size_t size,
                  uint16_t& index, bool virtualOnly = false) noexcept {
    if (!size) return false;
    // Linear, uniqueness-checked lookup. A vendor image may list sections out of
    // RVA order or overlap unrelated ranges; what matters is that the queried
    // range is covered by exactly one initialized section, so provenance is
    // never guessed from a sorted-order assumption. `virtualOnly` is the Expert
    // loaded-image view: the mapping is authoritative, so file raw extents (which
    // a packer can shrink to zero) need not cover a mapped range.
    int found = -1;
    for (size_t i = 0; i < sections.size(); ++i) {
        const Section& section = sections[i];
        if (rva < section.rva) continue;
        const uint32_t offset = rva - section.rva;
        if (offset >= section.virtualSize || size > section.virtualSize - offset ||
            (!virtualOnly && (offset >= section.rawSize || size > section.rawSize - offset))) continue;
        if (found >= 0) return false;   // ambiguous: the range is in two sections
        found = static_cast<int>(i);
    }
    if (found < 0) return false;
    index = static_cast<uint16_t>(found);
    return true;
}

// Names the exact optional-header field, value and section characteristic in
// the refusal, because this check is about the PE's declared AddressOfEntryPoint
// and never about the patch origin the caller asked to certify.
PatchAdmissionStatus refuse_entry_point(uint32_t entry, const Section* section) noexcept {
    if (section)
        return refuse_detail(PatchAdmissionCode::InvalidPeImage,
                             "PE AddressOfEntryPoint RVA 0x%X is in a section with flags 0x%X (no code characteristic); "
                             "the patch origin is verified separately, and Expert vendor tolerance skips this check",
                             entry, section->flags);
    return refuse_detail(PatchAdmissionCode::InvalidPeImage,
                         "PE AddressOfEntryPoint RVA 0x%X is outside any initialized section; "
                         "the patch origin is verified separately, and Expert vendor tolerance skips this check",
                         entry);
}

// Whole-instruction boundary scan used by Expert admission. Unlike the strict
// leaf grammar this allows relative branches and RIP-relative operands in the
// untouched tail: only the bytes at the origin are replaced, and the tail keeps
// running its original instructions. `consumed` is the first offset that could
// not be decoded (equal to body.size() when the whole buffer decoded).
PatchAdmissionStatus scan_window(std::span<const uint8_t> body, std::vector<uint32_t>& offsets,
                                 size_t& consumed) {
    offsets.clear();
    consumed = 0;
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    try {
        size_t off = 0;
        while (off < body.size()) {
            ZydisDecodedInstruction ins;
            ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, body.data() + off, body.size() - off, &ins, ops)))
                break;
            offsets.push_back(static_cast<uint32_t>(off));
            off += ins.length;
        }
        consumed = off;
        return accepted();
    } catch (const std::bad_alloc&) {
        return refuse(PatchAdmissionCode::ResourceFailure, "admission instruction window exhausted resources");
    }
}

// Expert body grammar: the certified window must decode start to end as whole
// instructions. It does not have to end in ret and may contain branches.
PatchAdmissionStatus verify_expert_window(std::span<const uint8_t> body, PatchAdmissionBoundaries& output) {
    std::vector<uint32_t> staged;
    size_t consumed = 0;
    auto status = scan_window(body, staged, consumed);
    if (!status) return status;
    if (body.empty() || body.size() > max_certified_body || consumed != body.size())
        return refuse(PatchAdmissionCode::UnsupportedBody,
                      "certified window must decode as whole instructions");
    try {
        staged.push_back(static_cast<uint32_t>(body.size()));
    } catch (const std::bad_alloc&) {
        return refuse(PatchAdmissionCode::ResourceFailure, "admission boundary list exhausted resources");
    }
    output.offsets = std::move(staged);
    return accepted();
}

PatchAdmissionStatus parse_headers(PatchAdmissionCertificateData& data, std::vector<Section>& sections,
                                   bool vendorTolerant) {
    const auto* headers = data.headers.data();
    const size_t nt = data.pe.ntHeaderOffset;
    const auto* optional = headers + nt + kNtPrefixSize;
    const uint32_t sectionAlignment = u32(optional + 32);
    const uint32_t fileAlignment = u32(optional + 36);
    const uint64_t preferredBase = u64(optional + 24);
    // Structural identity needed by everything below: PE32+, 16 directories, sane
    // alignment units, and an image size that describes the enumerated module.
    // Optional-header metadata that admission never reads (image base, clean
    // alignment of SizeOfImage/SizeOfHeaders) is strict-only: a vendor packer can
    // alter it without changing the mapped origin bytes.
    if (u16(optional) != 0x20b || u32(optional + 108) != 16 ||
        !power_of_two(sectionAlignment) || sectionAlignment < 4096 || sectionAlignment > 65536 ||
        !power_of_two(fileAlignment) || fileAlignment < 512 || fileAlignment > sectionAlignment ||
        data.pe.sizeOfImage != data.pe.module.size)
        return refuse(PatchAdmissionCode::InvalidPeImage, "unsupported/malformed PE32+ optional header or image size");
    if (!vendorTolerant &&
        (!preferredBase || preferredBase >= kUserEnd || (preferredBase & 0xffff) ||
         data.pe.sizeOfImage % sectionAlignment || data.pe.sizeOfHeaders % fileAlignment))
        return refuse_detail(PatchAdmissionCode::InvalidPeImage,
                             "optional header image base 0x%llX / image size 0x%X / headers 0x%X is not a clean layout",
                             static_cast<unsigned long long>(preferredBase), data.pe.sizeOfImage,
                             data.pe.sizeOfHeaders);

    uint64_t previousEnd = (uint64_t{data.pe.sizeOfHeaders} + sectionAlignment - 1) &
                           ~(uint64_t{sectionAlignment} - 1);
    sections.reserve(data.pe.sectionCount);
    for (size_t i = 0; i < data.pe.sectionCount; ++i) {
        const auto* raw = headers + data.pe.sectionTableOffset + i * kSectionSize;
        Section section{u32(raw + 12), u32(raw + 8), 0, u32(raw + 36), u32(raw + 20), u32(raw + 16)};
        section.extent = (std::max)(section.virtualSize, section.rawSize);
        /* Bounds and overflow are always required: they keep every later RVA
         * lookup inside the captured image. */
        if (!section.virtualSize || !section.extent ||
            !rva_fits(section.rva, section.extent, data.pe.sizeOfImage) ||
            (!section.rawSize && section.rawAddress) ||
            (section.rawSize && section.rawSize > UINT32_MAX - section.rawAddress))
            return refuse(PatchAdmissionCode::InvalidPeImage, "malformed PE section ranges");
        if (!vendorTolerant) {
            /* Clean-image layout: ordered, alignment-respecting, non-overlapping
             * virtual and file ranges. Expert admission relaxes these cosmetic
             * checks; the origin/pdata/unwind lookups still require unique
             * initialized-section provenance through find_section. */
            if (section.rva % sectionAlignment || section.rva < previousEnd ||
                (section.rawSize && (section.rawSize % fileAlignment || section.rawAddress % fileAlignment ||
                                     section.rawAddress < data.pe.sizeOfHeaders)))
                return refuse(PatchAdmissionCode::InvalidPeImage, "malformed/overlapping PE section ranges");
            for (const auto& previous : sections) {
                if (section.rawSize && previous.rawSize &&
                    section.rawAddress < uint64_t{previous.rawAddress} + previous.rawSize &&
                    previous.rawAddress < uint64_t{section.rawAddress} + section.rawSize)
                    return refuse(PatchAdmissionCode::InvalidPeImage, "overlapping section file provenance");
            }
        }
        previousEnd = (uint64_t{section.rva} + section.extent + sectionAlignment - 1) &
                      ~(uint64_t{sectionAlignment} - 1);
        if (!vendorTolerant && previousEnd > data.pe.sizeOfImage)
            return refuse(PatchAdmissionCode::InvalidPeImage, "section alignment extends past SizeOfImage");
        sections.push_back(section);
    }
    if (!vendorTolerant && previousEnd != data.pe.sizeOfImage)
        return refuse(PatchAdmissionCode::InvalidPeImage, "SizeOfImage does not describe the checked sections");
    // The optional-header AddressOfEntryPoint is metadata about the image, not
    // about the origin we were asked to certify. Vendor packers routinely strip
    // IMAGE_SCN_CNT_CODE from the real code section, so the declared entry point
    // lands outside every "code" section while the mapped code stays executable.
    // Expert vendor tolerance therefore skips this check entirely; the origin's
    // own section provenance, certified function prefix and mapping identity are
    // still verified fail-closed. Strict admission keeps the clean-image check.
    const uint32_t entry = u32(optional + 16);
    if (!vendorTolerant && entry) {
        uint16_t entrySection = 0;
        if (!find_section(sections, entry, 1, entrySection))
            return refuse_entry_point(entry, nullptr);
        if (!code_section(sections[entrySection]))
            return refuse_entry_point(entry, &sections[entrySection]);
    }
    for (size_t i = 0; i < 16; ++i) {
        const uint32_t rva = u32(optional + 112 + i * 8);
        const uint32_t size = u32(optional + 116 + i * 8);
        if (!rva && !size) continue;
        if (!rva || !size) {
            if (vendorTolerant && i != 3) continue;   // metadata admission never reads
            return refuse_detail(PatchAdmissionCode::InvalidPeImage,
                                 "data directory %zu has RVA 0x%X and size 0x%X (one is zero)", i, rva, size);
        }
        if (vendorTolerant) {
            // Vendor sizes can be inflated far past SizeOfImage. Only the origin's
            // own entry is read, and its RVA must still be table-aligned.
            if (i == 3 && (rva & 3))
                return refuse_detail(PatchAdmissionCode::InvalidPeImage,
                                     "exception directory RVA 0x%X is not 4-byte aligned", rva);
            continue;
        }
        if (i == 4 ? ((rva & 7) || size > UINT32_MAX - rva) :
                     !rva_fits(rva, size, data.pe.sizeOfImage))
            return refuse_detail(PatchAdmissionCode::InvalidPeImage,
                                 "data directory %zu RVA 0x%X size 0x%X is outside the image", i, rva, size);
    }
    data.pe.pdataRva = u32(optional + 112 + 3 * 8);
    data.pe.pdataSize = u32(optional + 116 + 3 * 8);
    return accepted();
}

PatchAdmissionStatus inspect_image(const PatchAdmissionSource& source, const PatchAdmissionSession& session,
                                  uintptr_t origin, PatchAdmissionCertificateData& data,
                                  bool vendorTolerant, size_t knownWindowSize = 0) {
    data.session = session;
    data.vendorTolerant = vendorTolerant;
    auto status = select_module(source, origin, data.pe.module);
    if (!status) return status;
    status = capture_mappings(source, {data.pe.module.base, data.pe.module.size}, kImage, data.imageMappings);
    if (!status) return status;

    std::array<uint8_t, kDosSize> dos{};
    status = image_read(source, data, 0, dos.data(), dos.size());
    if (!status) return status;
    const uint32_t nt = u32(dos.data() + 60);
    if (u16(dos.data()) != 0x5a4d || nt < kDosSize || (nt & 3) ||
        nt > patch_admission_limits::max_headers - kNtPrefixSize - kOptionalSize)
        return refuse(PatchAdmissionCode::InvalidPeImage, "DOS signature/e_lfanew is invalid or unbounded");
    std::array<uint8_t, kNtPrefixSize> prefix{};
    status = image_read(source, data, nt, prefix.data(), prefix.size());
    if (!status) return status;
    const uint16_t sectionCount = u16(prefix.data() + 6);
    if (u32(prefix.data()) != 0x4550 || u16(prefix.data() + 4) != 0x8664 ||
        u16(prefix.data() + 20) != kOptionalSize || !(u16(prefix.data() + 22) & 2))
        return refuse(PatchAdmissionCode::InvalidPeImage, "ordinary executable AMD64 PE32+ image required");
    if (!sectionCount || sectionCount > patch_admission_limits::max_sections)
        return refuse_detail(PatchAdmissionCode::BoundsExceeded,
                             "PE section count %u is zero or exceeds bound %zu",
                             sectionCount, patch_admission_limits::max_sections);
    std::array<uint8_t, kOptionalSize> optional{};
    status = image_read(source, data, nt + kNtPrefixSize, optional.data(), optional.size());
    if (!status) return status;
    const uint32_t headerSize = u32(optional.data() + 60);
    const size_t sectionOffset = size_t{nt} + kNtPrefixSize + kOptionalSize;
    const size_t minimumHeaders = sectionOffset + sectionCount * kSectionSize;
    if (headerSize < minimumHeaders || headerSize > patch_admission_limits::max_headers ||
        headerSize > data.pe.module.size)
        return refuse_detail(PatchAdmissionCode::BoundsExceeded,
                             "PE SizeOfHeaders 0x%X is outside 0x%zX..0x%zX (module size 0x%zX)",
                             headerSize, minimumHeaders, patch_admission_limits::max_headers,
                             data.pe.module.size);
    data.headers.resize(headerSize);
    status = image_read(source, data, 0, data.headers.data(), data.headers.size());
    if (!status) return status;
    if (std::memcmp(data.headers.data(), dos.data(), dos.size()) ||
        std::memcmp(data.headers.data() + nt, prefix.data(), prefix.size()) ||
        std::memcmp(data.headers.data() + nt + kNtPrefixSize, optional.data(), optional.size()))
        return refuse(PatchAdmissionCode::ChangedMetadata, "PE headers changed during complete read");
    data.pe.machine = u16(prefix.data() + 4);
    data.pe.timeDateStamp = u32(prefix.data() + 8);
    data.pe.sizeOfImage = u32(optional.data() + 56);
    data.pe.checksum = u32(optional.data() + 64);
    data.pe.sizeOfHeaders = headerSize;
    data.pe.ntHeaderOffset = nt;
    data.pe.sectionTableOffset = static_cast<uint32_t>(sectionOffset);
    data.pe.sectionCount = sectionCount;
    std::vector<Section> sections;
    status = parse_headers(data, sections, vendorTolerant);
    if (!status) return status;
    if (!data.pe.pdataRva || !data.pe.pdataSize)
        return refuse(PatchAdmissionCode::MissingFunction, "bounded PE exception directory required");
    const uint32_t originRva = static_cast<uint32_t>(origin - data.pe.module.base);
    uint16_t pdataSection = 0;

    if (!vendorTolerant) {
        // Strict clean-image path: the whole directory is complete, aligned,
        // bounded, unique and validated. Every entry is evidence.
        if ((data.pe.pdataRva & 3) || data.pe.pdataSize % kRuntimeFunctionSize)
            return refuse_detail(PatchAdmissionCode::InvalidRuntimeFunctions,
                                 "exception directory RVA 0x%X size 0x%X is not aligned to complete %zu-byte entries",
                                 data.pe.pdataRva, data.pe.pdataSize, kRuntimeFunctionSize);
        const size_t count = data.pe.pdataSize / kRuntimeFunctionSize;
        if (count > patch_admission_limits::max_runtime_functions)
            return refuse_detail(PatchAdmissionCode::BoundsExceeded,
                                 "exception directory count %zu exceeds bound %zu",
                                 count, patch_admission_limits::max_runtime_functions);
        if (!find_section(sections, data.pe.pdataRva, data.pe.pdataSize, pdataSection) ||
            !metadata_section(sections[pdataSection]))
            return refuse(PatchAdmissionCode::InvalidRuntimeFunctions, "exception directory lacks read-only initialized section provenance");
        data.pdata.resize(data.pe.pdataSize);
        status = image_read(source, data, data.pe.pdataRva, data.pdata.data(), data.pdata.size());
        if (!status) return status;
        data.pdataEntryRva = data.pe.pdataRva;

        uint32_t previousBegin = 0;
        uint32_t previousEnd = 0;
        bool found = false;
        bool interior = false;
        for (size_t i = 0; i < count; ++i) {
            const auto* entry = data.pdata.data() + i * kRuntimeFunctionSize;
            const uint32_t begin = u32(entry);
            const uint32_t end = u32(entry + 4);
            const uint32_t unwind = u32(entry + 8);
            uint16_t codeSection = 0;
            uint16_t unwindSection = 0;
            if (!begin || begin >= end || !rva_fits(begin, size_t{end} - begin, data.pe.sizeOfImage) ||
                !unwind || (unwind & 3) || !find_section(sections, begin, size_t{end} - begin, codeSection) ||
                !code_section(sections[codeSection]) || !find_section(sections, unwind, 4, unwindSection) ||
                !metadata_section(sections[unwindSection]))
                return refuse(PatchAdmissionCode::InvalidRuntimeFunctions, "RUNTIME_FUNCTION range/unwind RVA/section provenance is invalid");
            if (i && begin < previousBegin)
                return refuse(PatchAdmissionCode::InvalidRuntimeFunctions, "exception directory is not sorted by BeginAddress");
            if (i && begin < previousEnd)
                return refuse(PatchAdmissionCode::AmbiguousRuntimeFunction, "overlapping/duplicate RUNTIME_FUNCTION entries");
            previousBegin = begin;
            previousEnd = end;
            if (originRva > begin && originRva < end) interior = true;
            if (begin != originRva) continue;
            if (found) return refuse(PatchAdmissionCode::AmbiguousRuntimeFunction, "multiple function origins");
            found = true;
            data.functionIdentity = {begin, end, unwind, static_cast<uint32_t>(i),
                                     codeSection, pdataSection, unwindSection};
        }
        if (!found)
            return refuse(interior ? PatchAdmissionCode::OriginNotFunctionStart : PatchAdmissionCode::MissingFunction,
                          "origin is not a unique RUNTIME_FUNCTION BeginAddress");
    } else {
        // Expert vendor tolerance: never iterate or refuse on the declared entry
        // count; it can be inflated arbitrarily. Find the predecessor entry
        // (largest BeginAddress <= origin) by binary search over the bytes that
        // actually exist in the containing section, then verify that the origin is
        // contained in it. A mid-function origin is valid here: Expert admits a
        // cave entry patch, not a whole leaf function.
        if (data.pe.pdataRva & 3)
            return refuse_detail(PatchAdmissionCode::InvalidPeImage,
                                 "exception directory RVA 0x%X is not 4-byte aligned", data.pe.pdataRva);
        if (!find_section(sections, data.pe.pdataRva, kRuntimeFunctionSize, pdataSection, true) ||
            !metadata_section(sections[pdataSection]))
            return refuse(PatchAdmissionCode::InvalidRuntimeFunctions,
                          "exception directory entry lacks read-only initialized section provenance");
        const Section& psec = sections[pdataSection];
        uint64_t available = psec.virtualSize - (data.pe.pdataRva - psec.rva);
        if (data.pe.module.size > data.pe.pdataRva)
            available = (std::min)(available, uint64_t{data.pe.module.size - data.pe.pdataRva});
        available = (std::min)(available, uint64_t{data.pe.pdataSize});
        const uint64_t entryCount = available / kRuntimeFunctionSize;
        if (!entryCount)
            return refuse(PatchAdmissionCode::MissingFunction,
                          "exception directory has no complete entry at the declared RVA");

        auto read_entry = [&](uint64_t index, std::array<uint8_t, kRuntimeFunctionSize>& out) {
            const uint32_t rva = data.pe.pdataRva + static_cast<uint32_t>(index * kRuntimeFunctionSize);
            return image_read(source, data, rva, out.data(), out.size());
        };

        // Sorted ascending by BeginAddress; upper-bound for the predecessor.
        uint64_t lo = 0, hi = entryCount;
        std::array<uint8_t, kRuntimeFunctionSize> probe{};
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2;
            status = read_entry(mid, probe);
            if (!status) return status;
            if (u32(probe.data()) <= originRva) lo = mid + 1;
            else hi = mid;
        }
        if (!lo)
            return refuse_detail(PatchAdmissionCode::MissingFunction,
                                 "origin RVA 0x%X precedes every RUNTIME_FUNCTION BeginAddress", originRva);
        const uint64_t index = lo - 1;
        status = read_entry(index, probe);
        if (!status) return status;
        const uint32_t begin = u32(probe.data());
        const uint32_t end = u32(probe.data() + 4);
        const uint32_t unwind = u32(probe.data() + 8);
        if (originRva >= end)
            return refuse_detail(PatchAdmissionCode::OriginNotFunctionStart,
                                 "origin RVA 0x%X is not inside a RUNTIME_FUNCTION (predecessor Begin 0x%X End 0x%X)",
                                 originRva, begin, end);
        // Uniqueness without a scan: duplicates are adjacent in a sorted table.
        if (index) {
            std::array<uint8_t, kRuntimeFunctionSize> previous{};
            status = read_entry(index - 1, previous);
            if (!status) return status;
            if (u32(previous.data()) == begin)
                return refuse_detail(PatchAdmissionCode::AmbiguousRuntimeFunction,
                                     "multiple RUNTIME_FUNCTION entries share BeginAddress 0x%X", begin);
        }
        if (index + 1 < entryCount) {
            std::array<uint8_t, kRuntimeFunctionSize> next{};
            status = read_entry(index + 1, next);
            if (!status) return status;
            if (u32(next.data()) == begin)
                return refuse_detail(PatchAdmissionCode::AmbiguousRuntimeFunction,
                                     "multiple RUNTIME_FUNCTION entries share BeginAddress 0x%X", begin);
        }
        uint16_t codeSection = 0;
        uint16_t unwindSection = 0;
        if (!begin || begin >= end || !rva_fits(begin, size_t{end} - begin, data.pe.sizeOfImage) ||
            !unwind || (unwind & 3) || !find_section(sections, begin, size_t{end} - begin, codeSection, true) ||
            !code_section(sections[codeSection]) || !find_section(sections, unwind, 4, unwindSection, true) ||
            !metadata_section(sections[unwindSection]))
            return refuse_detail(PatchAdmissionCode::InvalidRuntimeFunctions,
                                 "RUNTIME_FUNCTION Begin 0x%X End 0x%X / unwind 0x%X has invalid range/unwind/section provenance",
                                 begin, end, unwind);
        data.functionIdentity = {begin, end, unwind, static_cast<uint32_t>(index),
                                 codeSection, pdataSection, unwindSection};
        data.pdataEntryRva = data.pe.pdataRva + static_cast<uint32_t>(index * kRuntimeFunctionSize);
        data.pdata.assign(probe.begin(), probe.end());

        // Certify a bounded window at the origin: whole instructions, at least the
        // five bytes the jump replaces. At a function entry the whole function is
        // used when it fits (the in-place mov form needs its terminal ret); a
        // mid-function origin uses the first instruction boundary at or past five.
        const uint32_t availableToEnd = end - originRva;
        if (availableToEnd < 5)
            return refuse_detail(PatchAdmissionCode::UnsupportedBody,
                                 "origin RVA 0x%X has only %u byte(s) before containing function End 0x%X",
                                 originRva, availableToEnd, end);
        const uint32_t maxWindow = static_cast<uint32_t>((std::min)(size_t{availableToEnd}, max_certified_body));
        uint32_t windowSize = 0;
        std::vector<uint8_t> window;
        if (knownWindowSize > 0) {
            // During recheck (e.g. Installed state before Disable), the 5-byte
            // jmp rel32 at origin decodes to 5 bytes even when the original
            // certified window was wider (e.g. 3B + 5B = 8B). Read the exact
            // certified window length so metadata and all installed bytes match.
            if (knownWindowSize < 5 || knownWindowSize > maxWindow)
                return refuse_detail(PatchAdmissionCode::ChangedMetadata,
                                     "certified window size %zu no longer fits at origin RVA 0x%X (max %u)",
                                     knownWindowSize, originRva, maxWindow);
            windowSize = static_cast<uint32_t>(knownWindowSize);
            window.resize(windowSize);
            status = image_read(source, data, originRva, window.data(), window.size(), true);
            if (!status) return status;
        } else {
            window.resize(maxWindow);
            status = image_read(source, data, originRva, window.data(), window.size(), true);
            if (!status) return status;
            std::vector<uint32_t> starts;
            size_t consumed = 0;
            status = scan_window(window, starts, consumed);
            if (!status) return status;
            if (originRva == begin && availableToEnd <= max_certified_body && consumed == availableToEnd) {
                windowSize = availableToEnd;
            } else {
                for (uint32_t start : starts)
                    if (start >= 5) { windowSize = start; break; }
                if (!windowSize && consumed >= 5) windowSize = consumed;
                if (!windowSize)
                    return refuse_detail(PatchAdmissionCode::UnsupportedBody,
                                         "origin RVA 0x%X cannot cover a five-byte entry with whole instructions before End 0x%X",
                                         originRva, end);
            }
            window.resize(windowSize);
        }
        data.originalBody = std::move(window);
        data.function = {origin, windowSize};
    }
    status = image_read(source, data, data.functionIdentity.unwindRva, data.leafUnwind.data(), data.leafUnwind.size());
    if (!status) return status;
    // Strict admission certifies whole leaf functions and keeps the frameless
    // leaf-unwind requirement. Expert certifies a patch window inside a possibly
    // prologued function; its unwind metadata is evidence, not a leaf proof.
    if (!vendorTolerant && data.leafUnwind != std::array<uint8_t, 4>{1, 0, 0, 0})
        return refuse(PatchAdmissionCode::UnsupportedUnwind, "only version-1 flag-free zero-prologue zero-code frameless leaf unwind is supported");
    data.patch = {origin, 5};
    if (vendorTolerant) {
        // Body and window were certified above.
        return accepted();
    }
    // Strict: the certified body is the WHOLE function, from its entry. Its length
    // comes from the exception directory entry, is bounded before any read, and
    // verify_patch_admission_body then proves a whole-instruction leaf.
    const uint32_t functionSize = data.functionIdentity.endRva - data.functionIdentity.beginRva;
    if (!functionSize || functionSize > max_certified_body)
        return refuse(PatchAdmissionCode::UnsupportedBody, "entire RUNTIME_FUNCTION must be a bounded whole-instruction leaf body");
    data.originalBody.resize(functionSize);
    data.function = {origin, functionSize};
    return image_read(source, data, originRva, data.originalBody.data(), data.originalBody.size(), true);
}

PatchAdmissionStatus compare_metadata(const PatchAdmissionCertificateData& expected,
                                     const PatchAdmissionCertificateData& actual) noexcept {
    if (expected.imageMappings != actual.imageMappings)
        return refuse(PatchAdmissionCode::ChangedMapping, "PE image mapping changed");
    if (expected.pe != actual.pe || expected.functionIdentity != actual.functionIdentity ||
        expected.function != actual.function || expected.patch != actual.patch ||
        expected.headers != actual.headers || expected.pdata != actual.pdata ||
        expected.pdataEntryRva != actual.pdataEntryRva || expected.leafUnwind != actual.leafUnwind)
        return refuse(PatchAdmissionCode::ChangedMetadata, "PE identity/header/section/pdata/unwind evidence changed");
    return accepted();
}

PatchAdmissionStatus confirm_reads(const PatchAdmissionSource& source, const PatchAdmissionCertificateData& data) {
    PatchAdmissionSession current;
    auto status = check_session(source, &data.session, current);
    if (!status) return status;
    PatchAdmissionModule module;
    status = select_module(source, data.function.address, module);
    if (!status) return status;
    if (module != data.pe.module)
        return refuse(PatchAdmissionCode::ChangedMetadata, "enumerated module identity changed");
    std::vector<uint8_t> copy(data.headers.size());
    status = image_read(source, data, 0, copy.data(), copy.size());
    if (!status) return status;
    if (copy != data.headers) return refuse(PatchAdmissionCode::ChangedMetadata, "loaded PE headers/sections changed");
    copy.resize(data.pdata.size());
    status = image_read(source, data, data.pdataEntryRva, copy.data(), copy.size());
    if (!status) return status;
    if (copy != data.pdata) return refuse(PatchAdmissionCode::ChangedBytes, "exception-directory evidence changed");
    std::array<uint8_t, 4> unwind{};
    status = image_read(source, data, data.functionIdentity.unwindRva, unwind.data(), unwind.size());
    if (!status) return status;
    if (unwind != data.leafUnwind) return refuse(PatchAdmissionCode::ChangedMetadata, "leaf unwind changed");
    std::vector<uint8_t> body(data.originalBody.size());
    status = image_read(source, data, static_cast<uint32_t>(data.function.address - data.pe.module.base),
                        body.data(), body.size(), true);
    if (!status) return status;
    if (body != data.originalBody) return refuse(PatchAdmissionCode::ChangedBytes, "complete function bytes changed");
    std::vector<PatchAdmissionMapping> mappings;
    status = capture_mappings(source, {data.pe.module.base, data.pe.module.size}, kImage, mappings);
    if (!status) return status;
    if (mappings != data.imageMappings)
        return refuse(PatchAdmissionCode::ChangedMapping, "PE image mapping changed during verification");
    return check_session(source, &data.session, current);
}

bool jump_target(uintptr_t origin, const uint8_t* instruction, uintptr_t& target) noexcept {
    uintptr_t next = 0;
    if (!range_end(origin, 5, next)) return false;
    const uint32_t raw = u32(instruction + 1);
    const int64_t displacement = raw < 0x80000000u ? int64_t{raw} : int64_t{raw} - (int64_t{1} << 32);
    if (displacement < 0) {
        const auto distance = static_cast<uintptr_t>(-displacement);
        if (distance >= next) return false;
        target = next - distance;
    } else {
        const auto distance = static_cast<uintptr_t>(displacement);
        if (distance >= kUserEnd - next) return false;
        target = next + distance;
    }
    return target != 0 && target < kUserEnd;
}

PatchAdmissionStatus check_cave(const PatchAdmissionSource& source, const PatchAdmissionCertificateData& data,
                              PatchAdmissionCaveRequirement requirement,
                              std::vector<PatchAdmissionMapping>& mappings) {
    uintptr_t caveEnd = 0;
    uintptr_t imageEnd = 0;
    if (!data.cave.span || data.cave.span > patch_admission_limits::max_cave_size ||
        !range_end(data.cave.address, data.cave.span, caveEnd) ||
        !range_end(data.pe.module.base, data.pe.module.size, imageEnd))
        return refuse(PatchAdmissionCode::BoundsExceeded, "owned cave address/span is invalid or unbounded");
    if (data.cave.address < imageEnd && data.pe.module.base < caveEnd)
        return refuse(PatchAdmissionCode::CaveRefused, "owned cave must not overlap the PE image");
    if (!source.validate_cave || !source.validate_cave(source.owner.get(), data.session, data.cave, requirement))
        return refuse(PatchAdmissionCode::CaveRefused, "caller did not validate exact-session cave ownership/lifecycle/span");
    auto status = capture_mappings(source, {data.cave.address, data.cave.span}, kPrivate, mappings);
    if (!status) return status;
    if (!source.validate_cave(source.owner.get(), data.session, data.cave, requirement))
        return refuse(PatchAdmissionCode::CaveRefused, "cave ownership/lifecycle changed during mapping verification");
    return accepted();
}

PatchAdmissionStatus install_body(const PatchAdmissionRequest& request, PatchAdmissionCertificateData& data) noexcept {
    // Strict admission certifies a whole leaf function. Expert certifies a bounded
    // window at the origin, which may be mid-function, so only whole-instruction
    // coverage is required there.
    auto status = data.vendorTolerant
        ? verify_expert_window(data.originalBody, data.originalBoundaries)
        : verify_patch_admission_body(data.originalBody, data.originalBoundaries);
    if (!status) return status;
    const size_t replacementSize = request.replacement.size();
    if (replacementSize == 0)
        return refuse(PatchAdmissionCode::UnsupportedPatch, "empty replacement");
    if (replacementSize > data.originalBody.size())
        return refuse(PatchAdmissionCode::UnsupportedPatch,
                      "replacement is larger than the certified function; widen the certified leaf, do not overwrite past it");
    data.installedBody = data.originalBody;
    std::copy(request.replacement.begin(), request.replacement.end(), data.installedBody.begin());
    const uint8_t first = data.installedBody[0];

    if (first == 0xb8) {
        // In-place constant return. Only meaningful when the whole body is the
        // 5-byte mov plus the terminal ret, so the untouched tail is still a leaf.
        if (data.originalBody.size() != 6 || replacementSize != 5)
            return refuse(PatchAdmissionCode::UnsupportedPatch, "mov-immediate replacement requires a six-byte leaf body");
        if (request.cave.address || request.cave.span)
            return refuse(PatchAdmissionCode::InvalidRequest, "mov replacement does not use a cave");
        data.kind = PatchAdmissionKind::MovEaxImmediate;
        return verify_patch_admission_body(data.installedBody, data.installedBoundaries);
    }

    if (first == 0xe9) {
        if (replacementSize != 5)
            return refuse(PatchAdmissionCode::UnsupportedPatch, "rel32 jmp must be exactly five bytes");
        uintptr_t destination = 0;
        if (!jump_target(request.origin, data.installedBody.data(), destination) || destination != request.cave.address)
            return refuse(PatchAdmissionCode::UnsupportedPatch, "rel32 target does not equal the caller-owned cave entry");
        data.kind = PatchAdmissionKind::JumpRel32;
    } else if (first == 0xff && data.installedBody.size() >= 14 &&
               data.installedBody[1] == 0x25 && data.installedBody[2] == 0 && data.installedBody[3] == 0 &&
               data.installedBody[4] == 0 && data.installedBody[5] == 0) {
        if (replacementSize != 14)
            return refuse(PatchAdmissionCode::UnsupportedPatch, "absolute jmp must be exactly fourteen bytes");
        const uint64_t absolute = u64(data.installedBody.data() + 6);
        if (absolute != static_cast<uint64_t>(request.cave.address))
            return refuse(PatchAdmissionCode::UnsupportedPatch, "absolute jmp pointer does not equal the caller-owned cave entry");
        data.kind = PatchAdmissionKind::JumpAbs64;
    } else {
        return refuse(PatchAdmissionCode::UnsupportedPatch,
                      "only mov-eax imm32, rel32 jmp, or 14-byte absolute jmp is supported");
    }

    data.cave = request.cave;
    // Installed boundaries: the jump entry at 0, then every original instruction
    // start in the untouched tail (>= replacement size), then the end sentinel. A
    // thread parked inside the replaced prefix is no longer on an installed
    // boundary and is refused; a thread in the tail still runs its original bytes.
    data.installedBoundaries.offsets.clear();
    try {
        data.installedBoundaries.offsets.push_back(0);
        for (uint32_t b : data.originalBoundaries.offsets)
            if (b >= replacementSize) data.installedBoundaries.offsets.push_back(b);
    } catch (const std::bad_alloc&) {
        return refuse(PatchAdmissionCode::ResourceFailure, "installed boundary list exhausted resources");
    }
    return accepted();
}

bool same_owner(const std::shared_ptr<void>& a, const std::shared_ptr<void>& b) noexcept {
    return a && b && a.get() == b.get() && !a.owner_before(b) && !b.owner_before(a);
}

PatchAdmissionStatus check_threads(const PatchAdmissionCertificateData& data,
                                  const PatchAdmissionStoppedView& stopped,
                                  PatchAdmissionByteState expectedState) {
    if (!stopped.complete || stopped.pid != data.session.pid || stopped.sessionID != data.session.id ||
        stopped.threads.empty() || stopped.threads.size() > patch_admission_limits::max_threads)
        return refuse(PatchAdmissionCode::InvalidStop, "complete nonempty bounded exact-session stopped thread set required");
    std::vector<uint32_t> tids;
    tids.reserve(stopped.threads.size());
    const uintptr_t functionEnd = data.function.address + data.function.size;
    const uintptr_t caveEnd = data.cave.address + data.cave.span;
    for (const auto& thread : stopped.threads) {
        if (!thread.tid || !thread.ripKnown || !thread.rip || thread.rip >= kUserEnd)
            return refuse(PatchAdmissionCode::InvalidStop, "every thread needs a known canonical x64 RIP and nonzero TID");
        tids.push_back(thread.tid);
        if (data.kind == PatchAdmissionKind::JumpRel32 && expectedState == PatchAdmissionByteState::Original &&
            thread.rip >= data.cave.address && thread.rip < caveEnd)
            return refuse(PatchAdmissionCode::UnsafeInstructionPointer, "thread RIP is in the undecoded owned cave span");
        if (thread.rip < data.function.address || thread.rip >= functionEnd) continue;
        const uint32_t offset = static_cast<uint32_t>(thread.rip - data.function.address);
        if (std::find(data.originalBoundaries.offsets.begin(), data.originalBoundaries.offsets.end(), offset) ==
                data.originalBoundaries.offsets.end() ||
            std::find(data.installedBoundaries.offsets.begin(), data.installedBoundaries.offsets.end(), offset) ==
                data.installedBoundaries.offsets.end())
            return refuse(PatchAdmissionCode::UnsafeInstructionPointer, "thread RIP is not an original AND installed instruction boundary");
    }
    std::sort(tids.begin(), tids.end());
    if (std::adjacent_find(tids.begin(), tids.end()) != tids.end())
        return refuse(PatchAdmissionCode::InvalidStop, "duplicate thread IDs do not prove a complete stopped set");
    return accepted();
}

} // namespace

PatchAdmissionStatus verify_patch_admission_body(std::span<const uint8_t> body,
                                                PatchAdmissionBoundaries& output) noexcept {
    // Decode into a local list and publish only on success: a refusal must leave
    // the caller's boundaries untouched (the contract the tests assert).
    std::vector<uint32_t> staged;
    if (body.empty() || body.size() > max_certified_body)
        return refuse(PatchAdmissionCode::UnsupportedBody, "body must be a bounded nonempty whole-instruction leaf");
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    try {
        size_t off = 0;
        bool endedWithRet = false;
        while (off < body.size()) {
            ZydisDecodedInstruction ins;
            ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, body.data() + off, body.size() - off, &ins, ops)))
                return refuse(PatchAdmissionCode::UnsupportedBody, "body does not decode as whole instructions");
            for (int k = 0; k < ins.operand_count_visible; ++k) {
                if (ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[k].imm.is_relative)
                    return refuse(PatchAdmissionCode::UnsupportedBody, "body must not contain a relative branch or call");
                if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[k].mem.base == ZYDIS_REGISTER_RIP)
                    return refuse(PatchAdmissionCode::UnsupportedBody, "body must not read data by RIP-relative address");
            }
            staged.push_back(static_cast<uint32_t>(off));
            const bool last = off + ins.length >= body.size();
            const auto mnemonic = static_cast<ZydisMnemonic>(ins.mnemonic);
            endedWithRet = last && (mnemonic == ZYDIS_MNEMONIC_RET);
            off += ins.length;
        }
        if (off != body.size())
            return refuse(PatchAdmissionCode::UnsupportedBody, "body instructions do not end on an exact boundary");
        if (!endedWithRet)
            return refuse(PatchAdmissionCode::UnsupportedBody, "body must end with a ret");
        staged.push_back(static_cast<uint32_t>(body.size()));   // exclusive end sentinel
    } catch (const std::bad_alloc&) {
        return refuse(PatchAdmissionCode::ResourceFailure, "admission boundary decode exhausted resources");
    }
    output.offsets = std::move(staged);
    return accepted();
}

PatchAdmissionCertificate::PatchAdmissionCertificate(PatchAdmissionSource source, PatchAdmissionCertificateData data)
    : source_(std::move(source)), data_(std::move(data)) {}

PatchAdmissionResult admit_patch(const PatchAdmissionSource& source, const PatchAdmissionRequest& request,
                                 bool expertVendorPe) noexcept {
    try {
        uintptr_t end = 0;
        if (!range_end(request.origin, 6, end))
            return {refuse(PatchAdmissionCode::InvalidRequest, "patch origin is invalid or wraps"), {}};
        if (request.replacement.empty() || request.replacement.size() > max_certified_body)
            return {refuse(PatchAdmissionCode::UnsupportedPatch, "replacement must be a bounded nonempty whole-instruction entry"), {}};
        PatchAdmissionSession session;
        auto status = check_session(source, nullptr, session);
        if (!status) return {status, {}};
        PatchAdmissionCertificateData data;
        status = inspect_image(source, session, request.origin, data, expertVendorPe);
        if (!status) return {status, {}};
        status = install_body(request, data);
        if (!status) return {status, {}};
        if (data.kind == PatchAdmissionKind::JumpRel32) {
            status = check_cave(source, data, PatchAdmissionCaveRequirement::OwnedUnpublished, data.caveMappings);
            if (!status) return {status, {}};
        }
        status = confirm_reads(source, data);
        if (!status) return {status, {}};
        if (data.kind == PatchAdmissionKind::JumpRel32) {
            std::vector<PatchAdmissionMapping> mappings;
            status = check_cave(source, data, PatchAdmissionCaveRequirement::OwnedUnpublished, mappings);
            if (!status) return {status, {}};
            if (mappings != data.caveMappings)
                return {refuse(PatchAdmissionCode::ChangedMapping, "owned cave mapping changed"), {}};
        }
        PatchAdmissionSession current;
        status = check_session(source, &session, current);
        if (!status) return {status, {}};
        return {accepted(), std::shared_ptr<const PatchAdmissionCertificate>(new PatchAdmissionCertificate(source, std::move(data)))};
    } catch (const std::bad_alloc&) {
        return {refuse(PatchAdmissionCode::ResourceFailure, "read-only admission exhausted bounded allocation resources"), {}};
    } catch (...) {
        return {refuse(PatchAdmissionCode::ReadFailure, "read-only source threw during admission"), {}};
    }
}

PatchAdmissionStatus recheck_patch_admission(const PatchAdmissionCertificate& certificate,
    const PatchAdmissionStoppedView& stopped, PatchAdmissionByteState expectedState) noexcept {
    try {
        const auto& source = certificate.source_;
        const auto& data = certificate.data_;
        if (!same_owner(source.owner, stopped.sessionOwner) ||
            (expectedState != PatchAdmissionByteState::Original && expectedState != PatchAdmissionByteState::Installed))
            return refuse(PatchAdmissionCode::InvalidStop, "same held session owner and explicit expected byte state required");
        auto status = check_threads(data, stopped, expectedState);
        if (!status) return status;
        PatchAdmissionSession current;
        status = check_session(source, &data.session, current);
        if (!status) return status;
        PatchAdmissionCertificateData actual;
        status = inspect_image(source, current, data.function.address, actual, data.vendorTolerant,
                               data.vendorTolerant ? data.function.size : 0);
        if (!status) return status;
        status = compare_metadata(data, actual);
        if (!status) return status;
        const auto& expected = expectedState == PatchAdmissionByteState::Original ? data.originalBody : data.installedBody;
        if (actual.originalBody != expected)
            return refuse(PatchAdmissionCode::ChangedBytes, "exact original/installed full function bytes are not present");
        status = confirm_reads(source, actual);
        if (!status) return status;
        if (data.kind == PatchAdmissionKind::JumpRel32) {
            const auto requirement = expectedState == PatchAdmissionByteState::Original ?
                PatchAdmissionCaveRequirement::OwnedUnpublished : PatchAdmissionCaveRequirement::OwnedRetainedImmutable;
            std::vector<PatchAdmissionMapping> mappings;
            status = check_cave(source, data, requirement, mappings);
            if (!status) return status;
            if (mappings != data.caveMappings)
                return refuse(PatchAdmissionCode::ChangedMapping, "owned cave mapping changed before apply/undo");
        }
        return check_session(source, &data.session, current);
    } catch (const std::bad_alloc&) {
        return refuse(PatchAdmissionCode::ResourceFailure, "read-only recheck exhausted bounded allocation resources");
    } catch (...) {
        return refuse(PatchAdmissionCode::ReadFailure, "read-only source threw during certificate recheck");
    }
}

} // namespace hx
