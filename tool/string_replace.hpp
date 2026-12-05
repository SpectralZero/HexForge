// string_replace.hpp — scoped, previewed string replacement (Phase F).
//
// A safe text/binary replace over live target memory. The two properties that
// make it safe:
//   1. Preview first: collect every match into a bounded list the operator can
//      review before anything is written.
//   2. Same-length only: the replacement must encode to exactly the same byte
//      length as the needle, so no allocation shifts and no neighbouring data is
//      moved. Apply re-scans and refuses if the live match count no longer equals
//      what the preview saw (the target changed underneath the preview).
#pragma once

#include "backend.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

struct StringReplacePreview {
    size_t matches = 0;
    bool truncated = false;            // hit the address cap; apply is refused
    std::vector<uintptr_t> addresses;  // up to the requested cap
};

// Scan `needle` (ASCII, or UTF-16LE when `utf16`) across the target. `writable_only`
// restricts to writable regions (the usual case for editable strings). When
// `hi > lo` the scan is confined to [lo, hi), which is what makes a scoped
// replacement practical (and keeps a self-scan from matching the tool's own
// needle buffer when the target is this process).
bool string_replace_preview(const Target& target, const std::string& needle, bool utf16,
                            bool writable_only, size_t cap, StringReplacePreview& out,
                            std::string* error = nullptr, uintptr_t lo = 0, uintptr_t hi = 0);

// Replace exactly the addresses the operator previewed. Apply verifies each one
// still contains `needle` (two-pass: validate all, then write all) and refuses
// without writing if any address is stale, if the preview was truncated, or if
// the encoded lengths differ. Working from the reviewed address list means a new
// match appearing after the preview is never rewritten silently.
bool string_replace_apply(const Target& target, const StringReplacePreview& preview,
                          const std::string& needle, const std::string& replacement,
                          bool utf16, size_t& replaced, std::string* error = nullptr);

} // namespace hx
