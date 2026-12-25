// region_timeline.cpp — Bounded region delta timeline & hard-logic helpers (ADR-056).
#include "region_timeline.hpp"

#include <cmath>
#include <cstring>

namespace hx {

bool RegionTimeline::configure(uintptr_t baseAddr, size_t regionBytes, std::string* error) {
    if (error) error->clear();
    if (!baseAddr || regionBytes < 4 || regionBytes > kTimelineMaxRegionBytes) {
        if (error) *error = "region timeline requires 4 B .. 4 MiB";
        return false;
    }
    base_ = baseAddr;
    size_ = regionBytes;
    frames_.clear();
    return true;
}

void RegionTimeline::clear() {
    frames_.clear();
}

bool RegionTimeline::push_frame(uint64_t timestampMs, const uint8_t* data, size_t len, std::string* error) {
    if (error) error->clear();
    if (!data || len != size_ || size_ == 0) {
        if (error) *error = "timeline frame size mismatch";
        return false;
    }
    if (frames_.size() >= kTimelineMaxFrames) {
        frames_.erase(frames_.begin());
    }
    TimelineFrame f;
    f.timestampMs = timestampMs;
    f.bytes.assign(data, data + len);
    frames_.push_back(std::move(f));
    return true;
}

std::vector<TimelineDelta> RegionTimeline::diff_frames(size_t idxA, size_t idxB, size_t maxDeltas) const {
    std::vector<TimelineDelta> out;
    if (idxA >= frames_.size() || idxB >= frames_.size()) return out;
    const auto& a = frames_[idxA].bytes;
    const auto& b = frames_[idxB].bytes;
    const size_t n = (a.size() < b.size() ? a.size() : b.size()) & ~size_t(3);
    for (size_t off = 0; off < n && out.size() < maxDeltas; off += 4) {
        uint32_t ua = 0, ub = 0;
        std::memcpy(&ua, a.data() + off, 4);
        std::memcpy(&ub, b.data() + off, 4);
        if (ua != ub) {
            TimelineDelta d;
            d.offset = off;
            d.oldU32 = ua;
            d.newU32 = ub;
            std::memcpy(&d.oldF32, &ua, 4);
            std::memcpy(&d.newF32, &ub, 4);
            out.push_back(d);
        }
    }
    return out;
}

std::vector<HardLogicCandidate> find_normalized_floats(const uint8_t* data, size_t len,
                                                       float lo, float hi, size_t maxResults) {
    std::vector<HardLogicCandidate> out;
    if (!data || len < 4) return out;
    const size_t n = len & ~size_t(3);
    for (size_t off = 0; off < n && out.size() < maxResults; off += 4) {
        float v = 0.0f;
        std::memcpy(&v, data + off, 4);
        if (std::isfinite(v) && v >= lo && v <= hi) {
            HardLogicCandidate c;
            c.offset = off;
            c.f32 = v;
            std::memcpy(&c.i32, data + off, 4);
            out.push_back(c);
        }
    }
    return out;
}

std::vector<HardLogicCandidate> find_small_enums(const uint8_t* data, size_t len,
                                                 int32_t lo, int32_t hi, size_t maxResults) {
    std::vector<HardLogicCandidate> out;
    if (!data || len < 4) return out;
    const size_t n = len & ~size_t(3);
    for (size_t off = 0; off < n && out.size() < maxResults; off += 4) {
        int32_t v = 0;
        std::memcpy(&v, data + off, 4);
        if (v >= lo && v <= hi) {
            HardLogicCandidate c;
            c.offset = off;
            c.i32 = v;
            std::memcpy(&c.f32, data + off, 4);
            out.push_back(c);
        }
    }
    return out;
}

} // namespace hx
