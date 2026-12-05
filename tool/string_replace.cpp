#include "string_replace.hpp"

#include <cstring>

namespace hx {
namespace {

constexpr size_t kChunk = 1u << 20;   // 1 MiB reads

bool region_readable(const RegionEntry& r) {
    if (r.state != MEM_COMMIT) return false;
    if (r.protect & PAGE_GUARD) return false;
    const DWORD p = r.protect & 0xFF;
    return p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_EXECUTE_READ ||
           p == PAGE_EXECUTE_READWRITE || p == PAGE_WRITECOPY || p == PAGE_EXECUTE_WRITECOPY;
}
bool region_writable(const RegionEntry& r) {
    if (!region_readable(r)) return false;
    const DWORD p = r.protect & 0xFF;
    return p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE ||
           p == PAGE_WRITECOPY || p == PAGE_EXECUTE_WRITECOPY;
}

std::string encode(const std::string& s, bool utf16) {
    if (!utf16) return s;
    std::string out;
    out.reserve(s.size() * 2);
    for (char c : s) { out.push_back(c); out.push_back('\0'); }
    return out;
}

} // namespace

bool string_replace_preview(const Target& target, const std::string& needle, bool utf16,
                            bool writable_only, size_t cap, StringReplacePreview& out,
                            std::string* error, uintptr_t lo, uintptr_t hi) {
    if (error) error->clear();
    out = {};
    if (needle.empty()) { if (error) *error = "nothing to search for"; return false; }
    if (cap == 0) cap = 4096;
    const std::string pat = encode(needle, utf16);
    if (pat.size() > (1u << 16)) { if (error) *error = "needle is too long"; return false; }
    if (!target.attached()) { if (error) *error = "no target attached"; return false; }

    const size_t plen = pat.size();
    const size_t overlap = plen > 1 ? plen - 1 : 0;
    const bool scoped = hi > lo;
    std::vector<uint8_t> buf;
    for (const auto& r : target.regions()) {
        if (writable_only ? !region_writable(r) : !region_readable(r)) continue;
        // Intersect the region with the requested range, if any.
        uintptr_t start = r.base;
        uintptr_t end = r.base + r.size;
        if (scoped) {
            if (start < lo) start = lo;
            if (end > hi) end = hi;
            if (end <= start) continue;
        }
        const size_t regionLen = (size_t)(end - start);
        if (regionLen < plen) continue;
        size_t off = 0;
        while (off < regionLen) {
            size_t want = regionLen - off;
            if (want > kChunk) want = kChunk;
            const bool last = (off + want >= regionLen);
            buf.resize(want);
            if (!target.read(start + off, buf.data(), want)) {
                off += want;   // skip an unreadable window, keep going
                continue;
            }
            // On non-final chunks stop before the overlap tail so the same match
            // is never counted twice; the next chunk rescans it with full context.
            const size_t limit = last ? want : (want > overlap ? want - overlap : 0);
            for (size_t i = 0; i + plen <= limit; ++i) {
                if (std::memcmp(buf.data() + i, pat.data(), plen) != 0) continue;
                if (out.addresses.size() >= cap) { out.truncated = true; out.matches = out.addresses.size(); return true; }
                out.addresses.push_back(start + off + i);
            }
            if (last) break;
            off += (want > overlap ? want - overlap : want);
        }
    }
    out.matches = out.addresses.size();
    return true;
}

bool string_replace_apply(const Target& target, const StringReplacePreview& preview,
                          const std::string& needle, const std::string& replacement,
                          bool utf16, size_t& replaced, std::string* error) {
    if (error) error->clear();
    replaced = 0;
    const std::string from = encode(needle, utf16);
    const std::string to = encode(replacement, utf16);
    if (from.empty()) { if (error) *error = "nothing to replace"; return false; }
    if (from.size() != to.size()) {
        if (error) *error = "replacement must be exactly the same length as the search text";
        return false;
    }
    if (preview.truncated) { if (error) *error = "the preview was truncated; narrow the scope first"; return false; }
    if (preview.addresses.empty()) { if (error) *error = "nothing was previewed"; return false; }

    // Two-pass: prove every previewed address still holds the needle before writing
    // anything, so a target that changed under the preview is refused atomically.
    std::vector<uint8_t> check(from.size());
    for (uintptr_t a : preview.addresses) {
        if (!target.read(a, check.data(), check.size()) ||
            std::memcmp(check.data(), from.data(), from.size()) != 0) {
            if (error) *error = "the target changed: a previewed address no longer contains the text";
            return false;
        }
    }
    for (uintptr_t a : preview.addresses) {
        if (!target.write(a, to.data(), to.size())) {
            if (error) *error = "write failed after " + std::to_string(replaced) + " replacement(s)";
            return false;
        }
        ++replaced;
    }
    return true;
}

} // namespace hx
