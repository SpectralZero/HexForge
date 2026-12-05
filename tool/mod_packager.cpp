#include "mod_packager.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace hx {
namespace {

// ── minimal JSON string-field reader over a flat object ─────────────────────
// The manifest schema is a flat object of string/number/array-of-string values.
// This reader is intentionally small and strict: it returns the raw string for a
// key and refuses a non-string where a string is required.
bool json_string_field(std::string_view json, const char* key, std::string& out) {
    const std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string_view::npos) return false;
    p = json.find(':', p + pat.size());
    if (p == std::string_view::npos) return false;
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' ||
                               json[p] == '\r' || json[p] == '\n')) ++p;
    if (p >= json.size() || json[p] != '"') return false;
    ++p;
    out.clear();
    while (p < json.size() && json[p] != '"') {
        char c = json[p++];
        if (c == '\\' && p < json.size()) {
            char e = json[p++];
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                default:  out.push_back(e);    break;
            }
        } else {
            out.push_back(c);
        }
    }
    return p < json.size() && json[p] == '"';
}

bool ends_with_ci(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size()) return false;
    const size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        unsigned char a = (unsigned char)s[off + i];
        unsigned char b = (unsigned char)suffix[i];
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}

bool has_ctrl_or_empty(const std::string& s) {
    if (s.empty()) return true;
    for (char c : s) if ((unsigned char)c < 0x20) return true;
    return false;
}

} // namespace

bool validate_mod_manifest(const std::string& manifestJson, std::string& entryName,
                           std::string* error) {
    auto fail = [&](const char* why) { if (error) *error = why; return false; };
    if (error) error->clear();
    if (manifestJson.size() > kMaxModManifest) return fail("manifest exceeds its size budget");
    if (manifestJson.find('\0') != std::string::npos) return fail("manifest contains an embedded NUL");
    if (manifestJson.find_first_of("{}\"") == std::string::npos) return fail("manifest is not a JSON object");

    std::string name, version, type, entry, category, audience;
    if (!json_string_field(manifestJson, "name", name) || has_ctrl_or_empty(name))
        return fail("manifest needs a non-empty \"name\"");
    if (!json_string_field(manifestJson, "version", version) || has_ctrl_or_empty(version))
        return fail("manifest needs a non-empty \"version\"");
    if (!json_string_field(manifestJson, "type", type) || has_ctrl_or_empty(type))
        return fail("manifest needs a \"type\" of native or lua");
    if (!json_string_field(manifestJson, "entry", entry) || has_ctrl_or_empty(entry))
        return fail("manifest needs a non-empty \"entry\"");
    if (entry.find_first_of("\\/:") != std::string::npos)
        return fail("\"entry\" must be a bare filename, not a path");

    bool isLua = false;
    if (_stricmp(type.c_str(), "lua") == 0) isLua = true;
    else if (_stricmp(type.c_str(), "native") != 0) return fail("\"type\" must be native or lua");

    if (isLua) {
        if (!ends_with_ci(entry, ".lua")) return fail("a lua mod's entry must end in .lua");
    } else {
        if (!ends_with_ci(entry, ".dll")) return fail("a native mod's entry must end in .dll");
    }

    // Advisory metadata, but if present it must use the known vocabulary.
    if (json_string_field(manifestJson, "category", category) && !category.empty()) {
        if (_stricmp(category.c_str(), "game") && _stricmp(category.c_str(), "app") &&
            _stricmp(category.c_str(), "research") && _stricmp(category.c_str(), "education"))
            return fail("unknown \"category\" (game/app/research/education)");
    }
    if (json_string_field(manifestJson, "audience", audience) && !audience.empty()) {
        if (_stricmp(audience.c_str(), "beginner") && _stricmp(audience.c_str(), "expert"))
            return fail("unknown \"audience\" (beginner/expert)");
    }

    entryName = entry;
    return true;
}

namespace {
void append_len_line(std::string& o, char tag, size_t len) {
    char head[48];
    std::snprintf(head, sizeof(head), "%c %zu\n", tag, len);
    o += head;
}
bool read_len_line(const std::string& b, size_t& pos, char want, size_t cap, size_t& len) {
    if (pos + 2 > b.size() || b[pos] != want || b[pos + 1] != ' ') return false;
    pos += 2;
    size_t v = 0, digits = 0;
    while (pos < b.size() && b[pos] >= '0' && b[pos] <= '9') {
        v = v * 10 + (size_t)(b[pos] - '0');
        if (++digits > 12) return false;
        ++pos;
    }
    if (!digits || pos >= b.size() || b[pos] != '\n' || v > cap) return false;
    ++pos;
    len = v;
    return true;
}
} // namespace

ModPackage build_mod_package(const ModPackageInput& input) {
    ModPackage result;
    auto fail = [&](const char* why) { result.ok = false; result.error = why; return result; };

    std::string entryFromManifest;
    std::string schemaError;
    if (!validate_mod_manifest(input.manifestJson, entryFromManifest, &schemaError))
        return fail(schemaError.c_str());
    if (input.entryName != entryFromManifest)
        return fail("the embedded file name does not match the manifest \"entry\"");
    if (input.entryBytes.empty()) return fail("the entry file is empty");
    if (input.entryBytes.size() > kMaxModEntry) return fail("the entry file exceeds its size budget");

    std::string o = "UMFPAK1\n";
    append_len_line(o, 'M', input.manifestJson.size());
    o += input.manifestJson; o += '\n';
    append_len_line(o, 'E', input.entryName.size());
    o += input.entryName; o += '\n';
    append_len_line(o, 'D', input.entryBytes.size());
    o += input.entryBytes; o += '\n';
    o += "END\n";

    result.ok = true;
    result.bytes = std::move(o);
    return result;
}

bool read_mod_package(const std::string& bytes, std::string& manifestJson,
                      std::string& entryName, std::string& entryBytes,
                      std::string* error) {
    auto fail = [&](const char* why) { if (error) *error = why; return false; };
    if (error) error->clear();
    if (bytes.size() < 9 || bytes.compare(0, 8, "UMFPAK1\n") != 0) return fail("not a .umf package");
    size_t pos = 8;

    size_t mlen = 0, elen = 0, dlen = 0;
    if (!read_len_line(bytes, pos, 'M', kMaxModManifest, mlen)) return fail("corrupt or oversized manifest header");
    if (mlen > bytes.size() - pos || pos + mlen + 1 > bytes.size() || bytes[pos + mlen] != '\n')
        return fail("truncated manifest payload");
    std::string manifest = bytes.substr(pos, mlen);
    pos += mlen + 1;

    if (!read_len_line(bytes, pos, 'E', 260, elen)) return fail("corrupt entry-name header");
    if (elen > bytes.size() - pos || pos + elen + 1 > bytes.size() || bytes[pos + elen] != '\n')
        return fail("truncated entry-name payload");
    std::string entry = bytes.substr(pos, elen);
    pos += elen + 1;

    if (!read_len_line(bytes, pos, 'D', kMaxModEntry, dlen)) return fail("corrupt data header");
    if (dlen > bytes.size() - pos || pos + dlen + 1 > bytes.size() || bytes[pos + dlen] != '\n')
        return fail("truncated data payload");
    std::string data = bytes.substr(pos, dlen);
    pos += dlen + 1;

    if (bytes.compare(pos, 4, "END\n") != 0) return fail("missing package terminator");
    if (pos + 4 != bytes.size()) return fail("trailing bytes after the package terminator");

    // Re-validate: a package that was hand-edited must fail exactly like build.
    std::string entryFromManifest;
    std::string schemaError;
    if (!validate_mod_manifest(manifest, entryFromManifest, &schemaError))
        return fail(schemaError.c_str());
    if (entry != entryFromManifest) return fail("entry name does not match the manifest");
    if (data.empty()) return fail("entry payload is empty");

    manifestJson = std::move(manifest);
    entryName = std::move(entry);
    entryBytes = std::move(data);
    return true;
}

} // namespace hx
