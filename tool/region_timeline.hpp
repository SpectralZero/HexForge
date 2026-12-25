// region_timeline.hpp — Bounded region delta timeline & hard-logic float/enum
// helpers (ADR-056). Read-only; capped at 64 frames x 4 MiB max per region.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

constexpr size_t kTimelineMaxFrames      = 64;
constexpr size_t kTimelineMaxRegionBytes = 4u * 1024u * 1024u;

struct TimelineFrame {
    uint64_t timestampMs = 0;
    std::vector<uint8_t> bytes;
};

struct TimelineDelta {
    size_t   offset   = 0;
    uint32_t oldU32   = 0;
    uint32_t newU32   = 0;
    float    oldF32   = 0.0f;
    float    newF32   = 0.0f;
};

struct HardLogicCandidate {
    size_t offset = 0;
    float  f32    = 0.0f;
    int32_t i32   = 0;
};

class RegionTimeline {
public:
    bool configure(uintptr_t baseAddr, size_t regionBytes, std::string* error = nullptr);
    void clear();
    bool push_frame(uint64_t timestampMs, const uint8_t* data, size_t len, std::string* error = nullptr);

    uintptr_t base() const { return base_; }
    size_t    region_size() const { return size_; }
    size_t    frame_count() const { return frames_.size(); }
    const TimelineFrame* frame(size_t index) const {
        return index < frames_.size() ? &frames_[index] : nullptr;
    }

    // Compute aligned 4-byte deltas between frameA and frameB (capped at maxDeltas).
    std::vector<TimelineDelta> diff_frames(size_t idxA, size_t idxB, size_t maxDeltas = 256) const;

private:
    uintptr_t base_ = 0;
    size_t    size_ = 0;
    std::vector<TimelineFrame> frames_;
};

// Hard-logic discovery helpers: locate normalized float meters (e.g. 0.0..1.0
// stealth/health/cooldown bars) or small state enums (e.g. weather/alert 0..20).
std::vector<HardLogicCandidate> find_normalized_floats(const uint8_t* data, size_t len,
                                                       float lo = 0.0001f, float hi = 1.0f,
                                                       size_t maxResults = 256);

std::vector<HardLogicCandidate> find_small_enums(const uint8_t* data, size_t len,
                                                 int32_t lo = 0, int32_t hi = 20,
                                                 size_t maxResults = 256);

} // namespace hx
