#pragma once

#include "patch_admission.hpp"

namespace hx {

enum class LeafCaveKind { ReturnImmediate, ContinueImmediate, PollAndContinue };

inline constexpr std::array<uint8_t, 19> kLeafPollBody{
    0xf0, 0x48, 0xff, 0x41, 0x08, 0xf3, 0x90, 0x48, 0x83, 0x39, 0x00,
    0x75, 0xf8, 0xf0, 0x48, 0xff, 0x49, 0x08, 0xc3};

struct LeafCaveCertificateData {
    // Shares the sealed original PE evidence, including complete headers/pdata,
    // exact held identity and image/cave mappings. No duplicate metadata scan.
    std::shared_ptr<const PatchAdmissionCertificate> original;
    LeafCaveKind kind = LeafCaveKind::ReturnImmediate;
    PatchAdmissionCave cave;
    std::array<uint8_t, 25> code{};
    uint8_t codeSize = 0;
    std::array<uint8_t, 5> boundaries{}; // Starts plus exclusive used-end sentinel.
    uint8_t boundaryCount = 0;
    uintptr_t continuation = 0;
    uintptr_t callee = 0;
    uintptr_t context = 0; // Aligned 16B {int64 hold, int64 in-flight} leaf ABI.
    PatchAdmissionFunctionIdentity calleeIdentity;
    std::array<uint8_t, 19> calleeBody{};
    std::array<uint8_t, 4> calleeUnwind{};
    std::vector<PatchAdmissionMapping> contextMappings;
};

class LeafCaveCertificate;
struct LeafCaveAdmissionResult {
    PatchAdmissionStatus status;
    std::shared_ptr<const LeafCaveCertificate> certificate;
    explicit operator bool() const noexcept { return static_cast<bool>(status) && certificate != nullptr; }
};

// Read-only HOST PLAN admission. Only:
//   B8 imm32 C3 (6B);
//   B8 imm32 E9 original+5 (10B);
//   48 B9 ctx64 E8 leaf-poll B8 imm32 E9 original+5 (25B).
// The original sealed E9 certificate must bind this same exact owned unpublished
// reservation and source owner. code is EXACT used extent, with no appended junk;
// the caller must also enforce used extent <= its declared allocation size.
// The custom poll ABI uses no shadow space, stack/nonvolatile/SIMD changes or
// Win32 calls. This does NOT admit arbitrary calls or nonleaf unwind/stack frames.
LeafCaveAdmissionResult admit_leaf_cave(const PatchAdmissionSource& source,
    std::shared_ptr<const PatchAdmissionCertificate> original, PatchAdmissionCave cave,
    std::span<const uint8_t> code) noexcept;

class LeafCaveCertificate {
public:
    const LeafCaveCertificateData& data() const noexcept { return data_; }
    std::shared_ptr<void> session_owner() const noexcept { return source_.owner; }

private:
    friend LeafCaveAdmissionResult admit_leaf_cave(const PatchAdmissionSource&,
        std::shared_ptr<const PatchAdmissionCertificate>, PatchAdmissionCave, std::span<const uint8_t>) noexcept;
    friend PatchAdmissionStatus recheck_leaf_cave(const LeafCaveCertificate&) noexcept;
    LeafCaveCertificate(PatchAdmissionSource source, LeafCaveCertificateData data);
    PatchAdmissionSource source_;
    LeafCaveCertificateData data_;
};

// Revalidates host plan, held identity, full PE metadata/mappings, callee code and
// leaf unwind, and context mapping/readability. Context VALUES may freely change.
// Accepts an unwritten owned unpublished cave or an immutable retained cave;
// never reads/requires initialized cave bytes, stops threads, executes, or writes.
// Publisher separately verifies COMPLETE initialized cave bytes and entry state
// under stop before publication/undo/recovery. Data lifetime/reclamation remains
// the caller's responsibility; mapping equality is not a reclaimed-data proof.
PatchAdmissionStatus recheck_leaf_cave(const LeafCaveCertificate& certificate) noexcept;

} // namespace hx
