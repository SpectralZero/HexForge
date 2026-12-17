// cluster.hpp — entity clustering from a seed (ADR-033).
//
// Given one known object address (e.g. [rcx] from a Find Writes hit), sample
// heuristic field types around it, scan writable memory for candidate objects,
// intersect candidates by distinctive field values, score by weighted field
// match fraction, refine with surrounding-byte similarity, and return the
// matches (capped at 200, refusal above). Read-only: never writes to the seed
// or any candidate. The pure logic lives here so the Studio and
// hexforge_data_test compile the same code.
#pragma once

#include "backend.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hx {

inline constexpr size_t kClusterMaxMatches = 200;
inline constexpr size_t kClusterMaxObjectSize = 0x1000;
inline constexpr size_t kClusterMaxSamples = 64;
inline constexpr size_t kClusterMinScorePercent = 80;   // 0.8 filter for UI/table

enum class ClusterFieldKind {
    Int32,
    Float,
    Pointer,
    Flag,       // one-byte or small boolean-like value
};

struct ClusterField {
    uint32_t offset = 0;
    ClusterFieldKind kind = ClusterFieldKind::Int32;
    uint32_t size = 4;
    // value at the seed
    uint64_t raw = 0;
    int64_t ival = 0;
    double fval = 0;
    double weight = 1.0;      // distinguishing power (higher = more selective)
    bool distinctive = false; // value is rare enough to constrain the scan
};

struct ClusterOptions {
    size_t objectSize = 0x80;        // bytes of the object to sample/compare
    size_t matchCap = kClusterMaxMatches;
    double minScore = 0.0;           // 0..1 threshold applied after scoring
    size_t maxScanBytes = 256u * 1024u * 1024u;   // bounded writable scan
    bool refineSurrounding = true;   // surrounding-byte similarity refinement
    uint32_t seedPreviewFields = 6;
};

struct ClusterMatch {
    uintptr_t addr = 0;
    double score = 0.0;              // 0..1 weighted field match + byte similarity
    double fieldFraction = 0.0;      // field-only match fraction
    double byteSimilarity = 0.0;     // surrounding byte similarity bonus
    std::vector<uint8_t> preview;    // first bytes of the object
};

struct ClusterResult {
    bool ok = false;
    std::string error;
    uintptr_t seed = 0;
    std::vector<ClusterField> fields;
    std::vector<ClusterMatch> matches;
    size_t candidatesScanned = 0;
    size_t candidatesTested = 0;
    bool capped = false;
};

// Heuristic field sampling around the seed (bounded by `objectSize`). Reads the
// seed object only; never writes.
std::vector<ClusterField> sample_cluster_fields(const Target& target, uintptr_t seed,
                                                size_t objectSize = 0x80);

// Field signature text for the UI ("+0x14 int32 30").
std::string cluster_field_text(const ClusterField& field);

// Cluster: sample the seed, scan writable memory for candidates whose field
// bytes match the seed, intersect by distinctive fields, score and refine.
// Refuses (ok=false) when the seed is unreadable, the target is detached, or
// the object size is out of bounds. Caps at `options.matchCap` and sets
// `capped`; a match list larger than 200 is refused before returning.
ClusterResult cluster_from_seed(const Target& target, uintptr_t seed,
                                const ClusterOptions& options = {},
                                std::atomic<bool>* cancel = nullptr,
                                std::atomic<float>* progress = nullptr);

// Copy addresses of matches (for "Copy all addresses").
std::vector<uintptr_t> cluster_addresses(const ClusterResult& result);

} // namespace hx
