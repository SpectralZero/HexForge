// cluster.cpp — heuristic field sampling and read-only seed clustering.
#include "cluster.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <windows.h>

namespace hx {

namespace {

bool sane_float32(float v) {
    if (v != v) return false;
    float a = fabsf(v);
    return a > 1e-4f && a < 1e9f;
}

bool looks_pointer(const Target& target, uint64_t q) {
    if (q < 0x10000 || q >= 0x00007FFFFFFFFFFFULL) return false;
    uint8_t probe = 0;
    return target.read((uintptr_t)q, &probe, 1);
}

bool read_seed(const Target& target, uintptr_t seed, size_t size, std::vector<uint8_t>& out) {
    if (!seed || !size || size > kClusterMaxObjectSize || !target.attached()) return false;
    if (size > UINTPTR_MAX - seed) return false;
    out.assign(size, 0);
    return target.read(seed, out.data(), out.size());
}

void classify_at(const Target& target, const uint8_t* data, size_t off, ClusterField& f) {
    uint8_t b[8] = {};
    memcpy(b, data + off, 8);
    uint64_t q = 0;
    memcpy(&q, b, 8);
    if (looks_pointer(target, q)) {
        f.kind = ClusterFieldKind::Pointer;
        f.size = 8;
        f.raw = q;
        f.ival = (int64_t)q;
        f.fval = 0;
        return;
    }
    if (b[0] <= 1 && b[1] == 0 && b[2] == 0 && b[3] == 0) {
        f.kind = ClusterFieldKind::Flag;
        f.size = 1;
        f.raw = b[0];
        f.ival = b[0];
        f.fval = 0;
        return;
    }
    float fv = 0;
    int32_t iv = 0;
    memcpy(&fv, b, 4);
    memcpy(&iv, b, 4);
    f.kind = (sane_float32(fv) && (iv > 0x100000 || iv < -0x100000)) ? ClusterFieldKind::Float
                                                                     : ClusterFieldKind::Int32;
    f.size = 4;
    f.raw = (uint32_t)iv;
    f.ival = iv;
    f.fval = fv;
}

bool field_matches(const Target& target, const ClusterField& f, uintptr_t candidate) {
    uint8_t b[8] = {};
    if (!target.read(candidate + f.offset, b, f.size)) return false;
    switch (f.kind) {
        case ClusterFieldKind::Pointer: {
            uint64_t q = 0;
            memcpy(&q, b, 8);
            return q == (uint64_t)f.ival;
        }
        case ClusterFieldKind::Float: {
            float fv = 0;
            memcpy(&fv, b, 4);
            return fabs((double)fv - f.fval) <= 1e-4 * (1.0 + fabs(f.fval));
        }
        case ClusterFieldKind::Flag:
            return b[0] == (uint8_t)f.ival;
        case ClusterFieldKind::Int32: {
            int32_t iv = 0;
            memcpy(&iv, b, 4);
            return iv == (int32_t)f.ival;
        }
    }
    return false;
}

double byte_similarity(const std::vector<uint8_t>& a, const uint8_t* b, size_t size) {
    if (!size) return 0.0;
    size_t same = 0;
    for (size_t i = 0; i < size; ++i) if (a[i] == b[i]) ++same;
    return (double)same / (double)size;
}

bool is_writable(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    const uint32_t b = protect & 0xFF;
    return b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
           b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
}

} // namespace

std::vector<ClusterField> sample_cluster_fields(const Target& target, uintptr_t seed,
                                                size_t objectSize) {
    std::vector<ClusterField> fields;
    if (!target.attached() || !seed || objectSize > kClusterMaxObjectSize) return fields;
    std::vector<uint8_t> bytes;
    if (!read_seed(target, seed, objectSize, bytes)) return fields;

    // Walk 8-byte lanes: a pointer lane is one field; otherwise two 4-byte
    // fields (a small 0/1 value becomes a flag in the low half).
    for (size_t off = 0; off + 8 <= bytes.size() && fields.size() + 2 <= kClusterMaxSamples; off += 8) {
        ClusterField lane;
        lane.offset = (uint32_t)off;
        classify_at(target, bytes.data(), off, lane);
        if (lane.kind == ClusterFieldKind::Pointer && lane.raw >= 0x10000) {
            fields.push_back(lane);
            continue;
        }
        for (int half = 0; half < 2 && fields.size() < kClusterMaxSamples; ++half) {
            ClusterField f;
            f.offset = (uint32_t)(off + half * 4);
            classify_at(target, bytes.data(), f.offset, f);
            if (f.kind == ClusterFieldKind::Pointer) {  // low dword looked pointer-like
                int32_t iv = 0;
                memcpy(&iv, bytes.data() + f.offset, 4);
                f.kind = ClusterFieldKind::Int32;
                f.size = 4;
                f.ival = iv;
                f.raw = (uint32_t)iv;
            }
            if (f.kind == ClusterFieldKind::Flag && half == 1) f.kind = ClusterFieldKind::Int32;
            fields.push_back(f);
        }
    }
    for (auto& f : fields) {
        switch (f.kind) {
            case ClusterFieldKind::Pointer:
                f.weight = 2.0;
                f.distinctive = true;
                break;
            case ClusterFieldKind::Float:
                f.weight = 1.5;
                f.distinctive = f.fval != 0;
                break;
            case ClusterFieldKind::Int32:
                f.weight = (f.ival == 0 || f.ival == 1) ? 0.25 : 1.0;
                f.distinctive = f.ival != 0 && f.ival != 1;
                break;
            case ClusterFieldKind::Flag:
                f.weight = 0.25;
                f.distinctive = false;
                break;
        }
    }
    return fields;
}

std::string cluster_field_text(const ClusterField& f) {
    char b[128] = "";
    switch (f.kind) {
        case ClusterFieldKind::Pointer:
            snprintf(b, sizeof(b), "+0x%X pointer %llX", f.offset, (unsigned long long)f.raw);
            break;
        case ClusterFieldKind::Float:
            snprintf(b, sizeof(b), "+0x%X float %.6g", f.offset, f.fval);
            break;
        case ClusterFieldKind::Flag:
            snprintf(b, sizeof(b), "+0x%X flag %lld", f.offset, (long long)f.ival);
            break;
        case ClusterFieldKind::Int32:
            snprintf(b, sizeof(b), "+0x%X int32 %lld", f.offset, (long long)f.ival);
            break;
        default:
            snprintf(b, sizeof(b), "+0x%X ?", f.offset);
            break;
    }
    return b;
}

ClusterResult cluster_from_seed(const Target& target, uintptr_t seed,
                                const ClusterOptions& options,
                                std::atomic<bool>* cancel,
                                std::atomic<float>* progress) {
    ClusterResult result;
    result.seed = seed;
    if (!target.attached()) { result.error = "attach to a target first"; return result; }
    if (!seed) { result.error = "seed address is zero"; return result; }
    if (options.objectSize < 8 || options.objectSize > kClusterMaxObjectSize) {
        result.error = "object size must be between 8 and 4096 bytes";
        return result;
    }
    if (options.matchCap == 0 || options.matchCap > kClusterMaxMatches) {
        result.error = "match cap must be between 1 and 200 (larger result sets are refused)";
        return result;
    }
    std::vector<uint8_t> seedBytes;
    if (!read_seed(target, seed, options.objectSize, seedBytes)) {
        result.error = "seed object is unreadable";
        return result;
    }
    auto regions = target.regions();
    bool seedWritable = false;
    for (const auto& r : regions) {
        if (seed >= r.base && seed < r.base + r.size) {
            seedWritable = is_writable(r.protect);
            break;
        }
    }
    if (!seedWritable) {
        result.error = "seed object is in non-writable memory; choose a writable entity instance";
        return result;
    }
    auto fields = sample_cluster_fields(target, seed, options.objectSize);
    if (fields.empty()) { result.error = "no fields could be sampled from the seed"; return result; }
    // If the object is too small to produce a distinctive field, still cluster
    // on the first non-zero field; refuse an all-zero seed.
    const ClusterField* needle = nullptr;
    for (const auto& f : fields) if (f.distinctive) { needle = &f; break; }
    if (!needle)
        for (const auto& f : fields) if (f.raw != 0) { needle = &f; break; }
    if (!needle) { result.error = "seed has no distinctive field values to match against"; return result; }
    result.fields = fields;

    std::vector<uint8_t> needleBytes(needle->size, 0);
    if (needle->kind == ClusterFieldKind::Pointer) {
        uint64_t q = (uint64_t)needle->ival;
        memcpy(needleBytes.data(), &q, 8);
    } else {
        memcpy(needleBytes.data(), seedBytes.data() + needle->offset, needle->size);
    }
    const uintptr_t needleOff = needle->offset;

    std::vector<uintptr_t> candidates;
    std::vector<ClusterMatch> matches;
    std::vector<uintptr_t> seenCandidates;
    double weightSum = 0;
    for (const auto& f : fields) weightSum += f.weight;
    if (weightSum <= 0) weightSum = 1.0;

    auto evaluate = [&](uintptr_t candidate) {
        ++result.candidatesTested;
        if (candidate > UINTPTR_MAX - options.objectSize) return;
        double weight = 0;
        for (const auto& f : fields)
            if (field_matches(target, f, candidate)) weight += f.weight;
        const double fraction = weight / weightSum;
        double sim = 0.0;
        if (options.refineSurrounding) {
            uint8_t preview[64] = {};
            const size_t len = std::min<size_t>(seedBytes.size(), sizeof(preview));
            if (target.read(candidate, preview, len))
                sim = byte_similarity(seedBytes, preview, len);
        }
        double score = options.refineSurrounding ? (0.85 * fraction + 0.15 * sim) : fraction;
        if (score < options.minScore) return;
        ClusterMatch m;
        m.addr = candidate;
        m.score = score;
        m.fieldFraction = fraction;
        m.byteSimilarity = sim;
        const size_t previewLen = std::min<size_t>(seedBytes.size(), 32);
        m.preview.assign(seedBytes.begin(), seedBytes.begin() + previewLen);
        if (target.read(candidate, m.preview.data(), m.preview.size())) {
            matches.push_back(std::move(m));
        }
    };

    // Bounded writable scan: search for the distinctive needle bytes directly,
    // testing each candidate object (the needle may appear at any offset in a
    // larger object, so subtracting needleOff yields the object base).
    size_t scanned = 0;
    std::vector<uint8_t> buffer(64 * 1024);
    const size_t needleLen = needleBytes.size();
    for (const auto& r : regions) {
        if (cancel && cancel->load()) { result.error = "cancelled"; result.matches.clear(); return result; }
        if (!is_writable(r.protect)) continue;
        if (r.size < needleLen + needleOff) continue;
        if (scanned >= options.maxScanBytes) break;
        const uintptr_t regionEnd = r.base + r.size;
        for (uintptr_t at = r.base; at < regionEnd && scanned < options.maxScanBytes;) {
            if (cancel && cancel->load()) { result.error = "cancelled"; result.matches.clear(); return result; }
            const size_t chunk = (size_t)std::min<size_t>(buffer.size(), (size_t)(regionEnd - at));
            if (chunk < needleLen) break;
            if (target.read(at, buffer.data(), chunk)) {
                scanned += chunk;
                for (size_t i = 0; i + needleLen <= chunk; ++i) {
                    if (memcmp(buffer.data() + i, needleBytes.data(), needleLen) != 0) continue;
                    const uintptr_t fieldAddr = at + i;
                    if (fieldAddr < needleOff) continue;
                    const uintptr_t cand = fieldAddr - needleOff;
                    if (!cand) continue;
                    if (candidates.size() > options.matchCap * 64 + 4096) continue;
                    if (std::binary_search(seenCandidates.begin(), seenCandidates.end(), cand)) continue;
                    seenCandidates.insert(std::lower_bound(seenCandidates.begin(), seenCandidates.end(), cand), cand);
                    candidates.push_back(cand);
                    evaluate(cand);
                    if (matches.size() > options.matchCap) {
                        result.error = "cluster result exceeds the 200-match cap; narrow the seed or lower the object size";
                        result.matches.clear();
                        return result;
                    }
                }
            }
            if (chunk <= needleLen) break;
            const size_t advance = chunk - (needleLen > 1 ? needleLen - 1 : 0);
            at += advance;
            if (progress && options.maxScanBytes)
                progress->store(std::min(1.0f, (float)((double)scanned / (double)options.maxScanBytes)));
        }
    }
    result.candidatesScanned = candidates.size();
    // The seed object itself is always part of its own cluster (score 1.0),
    // even though the scan may also find it.
    bool hasSeed = false;
    for (const auto& m : matches) if (m.addr == seed) { hasSeed = true; break; }
    if (!hasSeed) {
        ClusterMatch self;
        self.addr = seed;
        self.score = 1.0;
        self.fieldFraction = 1.0;
        self.byteSimilarity = options.refineSurrounding ? 1.0 : 0.0;
        const size_t previewLen = std::min<size_t>(seedBytes.size(), 32);
        self.preview.assign(seedBytes.begin(), seedBytes.begin() + previewLen);
        matches.push_back(std::move(self));
    }
    std::sort(matches.begin(), matches.end(), [](const ClusterMatch& a, const ClusterMatch& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.addr < b.addr;
    });
    if (matches.size() > options.matchCap || matches.size() > kClusterMaxMatches) {
        result.error = "cluster result exceeds the 200-match cap; narrow the seed or lower the object size";
        result.matches.clear();
        return result;
    }
    result.matches = std::move(matches);
    result.capped = result.matches.size() >= options.matchCap;
    result.ok = true;
    if (progress) progress->store(1.0f);
    return result;
}

std::vector<uintptr_t> cluster_addresses(const ClusterResult& result) {
    std::vector<uintptr_t> out;
    out.reserve(result.matches.size());
    for (const auto& m : result.matches) out.push_back(m.addr);
    return out;
}

} // namespace hx
