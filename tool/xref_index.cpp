#include "xref_index.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwctype>

namespace hx {

namespace {

constexpr const char* kMagic = "HEXXREF1";

std::string to_narrow(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    for (wchar_t c : w) {
        if (c > 0x7E || c < 0x20) { out.clear(); return out; }  // unsupported name
        out.push_back(static_cast<char>(c));
    }
    return out;
}

std::wstring to_wide(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (char c : s) out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    return out;
}

bool parse_u32(std::string_view text, uint32_t& out) {
    if (text.empty() || text.size() > 10) return false;
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint64_t>(c - '0');
        if (value > 0xFFFFFFFFull) return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

std::vector<std::string_view> split(std::string_view line, char sep) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    for (;;) {
        const size_t pos = line.find(sep, start);
        if (pos == std::string_view::npos) { parts.push_back(line.substr(start)); break; }
        parts.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

std::string_view trim(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) --e;
    return s.substr(b, e - b);
}

} // namespace

const char* xref_kind_name(XrefKind kind) noexcept {
    return kind == XrefKind::Label ? "label" : "comment";
}
const char* xref_kind_tag(XrefKind kind) noexcept {
    return kind == XrefKind::Label ? "L" : "C";
}

const char* xref_refusal_name(XrefRefusal refusal) noexcept {
    switch (refusal) {
        case XrefRefusal::None: return "none";
        case XrefRefusal::EmptyModule: return "empty module name";
        case XrefRefusal::InvalidModule: return "invalid module name";
        case XrefRefusal::EmptyText: return "empty annotation text";
        case XrefRefusal::TextTooLong: return "annotation text too long";
        case XrefRefusal::RvaOutOfRange: return "rva out of range";
        case XrefRefusal::TooManyEntries: return "too many annotations";
        case XrefRefusal::Duplicate: return "duplicate annotation";
        case XrefRefusal::InvalidFormat: return "invalid annotation file";
        case XrefRefusal::UnknownTag: return "unknown annotation tag";
        case XrefRefusal::NegativeRva: return "negative rva";
        case XrefRefusal::BudgetExceeded: return "annotation file too large";
    }
    return "unknown";
}

bool xref_valid_module(const std::wstring& module) noexcept {
    if (module.empty() || module.size() > 260) return false;
    for (wchar_t c : module) {
        if (c < 0x20) return false;
        if (c == L'|' || c == L'\n' || c == L'\r' || c == L'\t') return false;
    }
    return true;
}

bool xref_valid_text(std::string_view text) noexcept {
    if (text.empty() || text.size() > XrefStore::kMaxText) return false;
    for (char c : text) {
        if (c == '\n' || c == '\r') return false;
        if (static_cast<unsigned char>(c) < 0x20 && c != '\t') return false;
    }
    return true;
}

std::wstring XrefStore::normalise(const std::wstring& module) {
    std::wstring out = module;
    for (wchar_t& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

XrefStore::ModuleData* XrefStore::find_module(const std::wstring& module) {
    auto it = modules_.find(normalise(module));
    return it == modules_.end() ? nullptr : &it->second;
}

bool XrefStore::set_module(const std::wstring& module, const XrefBuildStamp& stamp,
                           std::string* error) {
    if (!xref_valid_module(module)) {
        if (error) *error = xref_refusal_name(XrefRefusal::InvalidModule);
        return false;
    }
    if (modules_.size() >= kMaxModules && modules_.find(normalise(module)) == modules_.end()) {
        if (error) *error = "too many modules";
        return false;
    }
    modules_[normalise(module)].stamp = stamp;
    return true;
}

XrefRefusal XrefStore::set(const std::wstring& module, uint32_t rva, XrefKind kind,
                           std::string_view text, std::string* error) {
    auto refuse = [&](XrefRefusal why) {
        if (error) *error = xref_refusal_name(why);
        return why;
    };
    if (module.empty()) return refuse(XrefRefusal::EmptyModule);
    if (!xref_valid_module(module)) return refuse(XrefRefusal::InvalidModule);
    if (text.empty()) return refuse(XrefRefusal::EmptyText);
    if (text.size() > kMaxText) return refuse(XrefRefusal::TextTooLong);
    if (!xref_valid_text(text)) return refuse(XrefRefusal::InvalidFormat);
    if (rva > kMaxRva) return refuse(XrefRefusal::RvaOutOfRange);

    auto& data = modules_[normalise(module)];
    auto& bucket = kind == XrefKind::Label ? data.labels : data.comments;
    const bool replacing = bucket.find(rva) != bucket.end();
    if (!replacing && entries_ >= kMaxEntries) return refuse(XrefRefusal::TooManyEntries);

    XrefEntry entry;
    entry.rva = rva;
    entry.kind = kind;
    entry.text.assign(text);
    bucket[rva] = std::move(entry);
    if (!replacing) ++entries_;
    return XrefRefusal::None;
}

bool XrefStore::erase(const std::wstring& module, uint32_t rva, XrefKind kind) {
    auto* data = find_module(module);
    if (!data) return false;
    auto& bucket = kind == XrefKind::Label ? data->labels : data->comments;
    auto it = bucket.find(rva);
    if (it == bucket.end()) return false;
    bucket.erase(it);
    if (entries_) --entries_;
    return true;
}

const XrefEntry* XrefStore::find(const std::wstring& module, uint32_t rva, XrefKind kind) const {
    auto it = modules_.find(normalise(module));
    if (it == modules_.end()) return nullptr;
    const auto& bucket = kind == XrefKind::Label ? it->second.labels : it->second.comments;
    auto entry = bucket.find(rva);
    return entry == bucket.end() ? nullptr : &entry->second;
}

size_t XrefStore::entry_count() const noexcept { return entries_; }

void XrefStore::clear() noexcept { modules_.clear(); entries_ = 0; }

std::vector<XrefEntry> XrefStore::entries_for(const std::wstring& module) const {
    std::vector<XrefEntry> out;
    auto it = modules_.find(normalise(module));
    if (it == modules_.end()) return out;
    out.reserve(it->second.labels.size() + it->second.comments.size());
    for (const auto& kv : it->second.labels) out.push_back(kv.second);
    for (const auto& kv : it->second.comments) out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const XrefEntry& a, const XrefEntry& b) {
        if (a.rva != b.rva) return a.rva < b.rva;
        return static_cast<int>(a.kind) < static_cast<int>(b.kind);
    });
    return out;
}

std::vector<std::wstring> XrefStore::stale_modules(
    const std::map<std::wstring, XrefBuildStamp>& live) const {
    std::vector<std::wstring> stale;
    for (const auto& kv : modules_) {
        auto found = live.find(kv.first);
        // A module that is gone cannot be verified; that is not "stale", it is
        // absent, and the caller decides what to do about it.
        if (found == live.end()) continue;
        // Two known stamps that differ are a different build. A stored stamp we
        // never recorded cannot be checked, so it is not claimed stale.
        if (kv.second.stamp.known && found->second.known && !(kv.second.stamp == found->second))
            stale.push_back(kv.first);
    }
    return stale;
}

std::string XrefStore::serialize() const {
    std::string out;
    out += kMagic;
    out += '\n';
    // Deterministic: modules_ is a std::map on the normalised (lowercased) name,
    // and each bucket is a std::map on rva.
    for (const auto& kv : modules_) {
        const std::string name = to_narrow(kv.first);
        if (name.empty()) continue;   // a name we cannot represent is skipped, not mangled
        const XrefBuildStamp& s = kv.second.stamp;
        out += "@|";
        out += name;
        out += '|';
        out += std::to_string(s.known ? 1 : 0);
        out += '|';
        out += std::to_string(s.timestamp);
        out += '|';
        out += std::to_string(s.checksum);
        out += '|';
        out += std::to_string(s.imageSize);
        out += '\n';
        for (const auto& e : kv.second.labels) {
            out += "L|";
            out += std::to_string(e.first);
            out += '|';
            out += e.second.text;
            out += '\n';
        }
        for (const auto& e : kv.second.comments) {
            out += "C|";
            out += std::to_string(e.first);
            out += '|';
            out += e.second.text;
            out += '\n';
        }
    }
    return out;
}

bool XrefStore::parse(std::string_view text, XrefStore& out, std::string* error) {
    auto fail = [&](XrefRefusal why, const std::string& detail) {
        if (error) {
            *error = xref_refusal_name(why);
            if (!detail.empty()) *error += ": " + detail;
        }
        return false;
    };
    if (text.size() > kMaxFileBytes) return fail(XrefRefusal::BudgetExceeded, "");

    XrefStore staged;
    std::wstring current;
    bool saw_magic = false;

    size_t pos = 0;
    size_t line_no = 0;
    while (pos <= text.size()) {
        const size_t end = text.find('\n', pos);
        const std::string_view raw = text.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
        pos = end == std::string_view::npos ? text.size() + 1 : end + 1;
        ++line_no;
        const std::string_view line = trim(raw);
        if (line.empty()) continue;

        if (!saw_magic) {
            if (line != kMagic) return fail(XrefRefusal::InvalidFormat, "missing " + std::string(kMagic));
            saw_magic = true;
            continue;
        }

        if (line[0] == '@') {
            // @|name|known|timestamp|checksum|size
            const auto parts = split(line, '|');
            if (parts.size() != 6 || parts[0] != "@") return fail(XrefRefusal::InvalidFormat, "module header");
            if (parts[1].empty()) return fail(XrefRefusal::InvalidModule, "");
            XrefBuildStamp stamp;
            uint32_t known = 0;
            if (!parse_u32(parts[2], known) || !parse_u32(parts[3], stamp.timestamp) ||
                !parse_u32(parts[4], stamp.checksum) || !parse_u32(parts[5], stamp.imageSize))
                return fail(XrefRefusal::InvalidFormat, "module numbers");
            stamp.known = known != 0;
            current = to_wide(parts[1]);
            if (!staged.set_module(current, stamp, error)) return false;
            continue;
        }

        if (current.empty()) return fail(XrefRefusal::InvalidFormat, "annotation before module");

        // L|rva|text  or  C|rva|text
        const auto parts = split(line, '|');
        if (parts.size() < 3) return fail(XrefRefusal::InvalidFormat, "annotation row");
        XrefKind kind;
        if (parts[0] == "L") kind = XrefKind::Label;
        else if (parts[0] == "C") kind = XrefKind::Comment;
        else return fail(XrefRefusal::UnknownTag, std::string(parts[0]));
        uint32_t rva = 0;
        if (!parse_u32(parts[1], rva)) return fail(XrefRefusal::NegativeRva, std::string(parts[1]));
        // Text is the remainder, so it may itself contain '|'.
        const size_t text_at = line.find('|', line.find('|') + 1) + 1;
        const std::string_view body = line.substr(text_at);
        const XrefRefusal refused = staged.set(current, rva, kind, body, error);
        if (refused != XrefRefusal::None) return false;
    }

    if (!saw_magic) return fail(XrefRefusal::InvalidFormat, "empty file");
    out = std::move(staged);
    return true;
}

} // namespace hx
