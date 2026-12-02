#pragma once

// Module+RVA keyed annotations (Phase E).
//
// The point of keying by module *name + RVA* instead of an absolute address is
// that annotations survive ASLR: the next run loads the module somewhere else and
// the label still points at the same instruction. The point of also recording a
// build stamp is that the next run may be a *different build*, where that RVA
// holds different code — so a stamp mismatch must be visible, not silently
// trusted.
//
// Deliberately pure: no process handle and no file I/O. Parsing, ordering and
// refusal are testable without a live target; the caller does the read/write.

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace hx {

// Identity of a loaded module image, used to detect "same name, different build".
struct XrefBuildStamp {
    bool known = false;
    uint32_t timestamp = 0;      // IMAGE_FILE_HEADER.TimeDateStamp
    uint32_t checksum = 0;       // OptionalHeader.CheckSum
    uint32_t imageSize = 0;      // OptionalHeader.SizeOfImage
    bool operator==(const XrefBuildStamp&) const = default;
};

enum class XrefKind { Label, Comment };
const char* xref_kind_name(XrefKind kind) noexcept;
const char* xref_kind_tag(XrefKind kind) noexcept;

struct XrefEntry {
    uint32_t rva = 0;
    XrefKind kind = XrefKind::Label;
    std::string text;
    bool operator==(const XrefEntry&) const = default;
};

enum class XrefRefusal {
    None,
    EmptyModule,
    InvalidModule,
    EmptyText,
    TextTooLong,
    RvaOutOfRange,
    TooManyEntries,
    Duplicate,
    InvalidFormat,
    UnknownTag,
    NegativeRva,
    BudgetExceeded,
};
const char* xref_refusal_name(XrefRefusal refusal) noexcept;

// An ordered, deduplicated set of annotations for one process image set.
class XrefStore {
public:
    static constexpr size_t kMaxModules = 512;
    static constexpr size_t kMaxEntries = 65536;
    static constexpr size_t kMaxText = 512;
    static constexpr size_t kMaxFileBytes = 16u << 20;
    static constexpr uint32_t kMaxRva = 0xFFFFFFFFu;

    // Registers the build stamp for a module. A module that already has a
    // different stamp is a new build: its annotations are kept but reported
    // stale by `stale_modules`, so a caller can ask before trusting them.
    bool set_module(const std::wstring& module, const XrefBuildStamp& stamp, std::string* error = nullptr);

    // Add or replace the annotation of `kind` at (module, rva). Replacing the
    // same kind is an edit, not a duplicate; adding the same text twice is also
    // an edit. Returns the refusal reason on failure and changes nothing.
    XrefRefusal set(const std::wstring& module, uint32_t rva, XrefKind kind, std::string_view text,
                    std::string* error = nullptr);

    bool erase(const std::wstring& module, uint32_t rva, XrefKind kind);
    const XrefEntry* find(const std::wstring& module, uint32_t rva, XrefKind kind) const;
    size_t entry_count() const noexcept;
    bool empty() const noexcept { return entries_ == 0; }
    void clear() noexcept;

    // Deterministic order: module name (case-insensitive), then rva, then kind.
    std::vector<XrefEntry> entries_for(const std::wstring& module) const;
    // Modules whose recorded stamp differs from `live`, i.e. annotations written
    // against a different build of that module.
    std::vector<std::wstring> stale_modules(const std::map<std::wstring, XrefBuildStamp>& live) const;

    std::string serialize() const;
    static bool parse(std::string_view text, XrefStore& out, std::string* error = nullptr);

private:
    struct ModuleData {
        XrefBuildStamp stamp;
        std::map<uint32_t, XrefEntry> labels;    // one label per address
        std::map<uint32_t, XrefEntry> comments;  // one comment per address
    };
    static std::wstring normalise(const std::wstring& module);
    ModuleData* find_module(const std::wstring& module);

    std::map<std::wstring, ModuleData> modules_;   // keyed by lowercased name
    size_t entries_ = 0;
};

// Helpers for the tools' own validation.
bool xref_valid_module(const std::wstring& module) noexcept;
bool xref_valid_text(std::string_view text) noexcept;

} // namespace hx
