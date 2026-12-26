#include "ct_import.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cwctype>

namespace hx {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace((unsigned char)s.front())) s.remove_prefix(1);
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.remove_suffix(1);
    return s;
}

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// Return the text between <tag ...> and </tag>, or "" when absent. Handles a
// self-closing <tag/> as absent. Handles attributes on the open tag.
std::string_view element(std::string_view block, std::string_view tag) {
    const std::string open = "<" + std::string(tag);
    size_t at = block.find(open);
    if (at == std::string_view::npos) return {};
    size_t nameEnd = at + open.size();
    if (nameEnd < block.size() && block[nameEnd] != '>' && !std::isspace((unsigned char)block[nameEnd]) &&
        block[nameEnd] != '/')
        return {};
    size_t gt = block.find('>', at);
    if (gt == std::string_view::npos) return {};
    if (gt > at && block[gt - 1] == '/') return {};   // self-closing
    const std::string close = "</" + std::string(tag) + ">";
    size_t end = block.find(close, gt);
    if (end == std::string_view::npos) return {};
    return block.substr(gt + 1, end - gt - 1);
}

// Decode minimal XML character entities inside script/description text.
std::string xml_unescape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            if (s.substr(i, 4) == "&lt;")       { out.push_back('<'); i += 3; continue; }
            if (s.substr(i, 4) == "&gt;")       { out.push_back('>'); i += 3; continue; }
            if (s.substr(i, 5) == "&amp;")      { out.push_back('&'); i += 4; continue; }
            if (s.substr(i, 6) == "&quot;")     { out.push_back('"'); i += 5; continue; }
            if (s.substr(i, 6) == "&apos;")     { out.push_back('\''); i += 5; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

// The format wraps descriptions in quotes: "Ammo". Strip one matching pair.
std::string unquote(std::string_view s) {
    std::string t = xml_unescape(trim(s));
    if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') || (t.front() == '\'' && t.back() == '\'')))
        return t.substr(1, t.size() - 2);
    return t;
}

std::wstring widen_ascii(const std::string& s) {
    std::wstring w;
    w.reserve(s.size());
    for (char c : s) w.push_back((wchar_t)(unsigned char)c);
    return w;
}

bool parse_hex(std::string_view text, uintptr_t& out) {
    text = trim(text);
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text.remove_prefix(2);
    if (text.empty()) return false;
    uint64_t v = 0;
    for (char c : text) {
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        if (v > (UINT64_MAX - (uint64_t)d) / 16u) return false;
        v = v * 16 + (uint64_t)d;
        if (v > UINTPTR_MAX) return false;
    }
    out = (uintptr_t)v;
    return true;
}

bool parse_signed_hex(std::string_view text, int64_t& out) {
    text = trim(text);
    if (text.empty()) return false;
    bool neg = false;
    if (text.front() == '-') { neg = true; text.remove_prefix(1); }
    else if (text.front() == '+') { text.remove_prefix(1); }
    text = trim(text);
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text.remove_prefix(2);
    if (text.empty()) return false;
    uint64_t v = 0;
    for (char c : text) {
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        if (v > (0x7FFFFFFFFFFFFFFFull - (uint64_t)d) / 16u) return false;
        v = v * 16 + (uint64_t)d;
    }
    out = neg ? -(int64_t)v : (int64_t)v;
    return true;
}

bool is_ident_char(char c) {
    return std::isalnum((unsigned char)c) || c == '_';
}

bool is_valid_symbol_name(std::string_view s) {
    if (s.empty() || s.size() > 64) return false;
    if (!(std::isalpha((unsigned char)s.front()) || s.front() == '_')) return false;
    for (char c : s) {
        if (!is_ident_char(c)) return false;
    }
    // Reject module-looking names (.exe/.dll) — those are handled by moduleRelative.
    return true;
}

// Parse <Offset>...</Offset> children inside an <Offsets> block and reverse
// them from bottom-to-top XML storage into base-to-leaf dereference order.
bool parse_ct_offsets(std::string_view offsetsBlock, std::vector<int64_t>& out, std::string& reason) {
    out.clear();
    size_t pos = 0;
    while (pos < offsetsBlock.size()) {
        size_t start = offsetsBlock.find("<Offset", pos);
        if (start == std::string_view::npos) break;
        size_t nameEnd = start + 7;
        if (nameEnd < offsetsBlock.size() && offsetsBlock[nameEnd] != '>' &&
            !std::isspace((unsigned char)offsetsBlock[nameEnd]) && offsetsBlock[nameEnd] != '/') {
            pos = nameEnd;
            continue;
        }
        size_t gt = offsetsBlock.find('>', start);
        if (gt == std::string_view::npos) { reason = "malformed <Offset> tag"; return false; }
        size_t close = offsetsBlock.find("</Offset>", gt);
        if (close == std::string_view::npos) { reason = "unterminated <Offset> tag"; return false; }
        std::string_view valText = offsetsBlock.substr(gt + 1, close - gt - 1);
        pos = close + 9;
        if (out.size() >= kCtMaxPointerDepth) {
            reason = "pointer chain exceeds max depth (" + std::to_string(kCtMaxPointerDepth) + ")";
            return false;
        }
        int64_t off = 0;
        if (!parse_signed_hex(valText, off)) {
            reason = "invalid hex offset '" + std::string(trim(valText)) + "'";
            return false;
        }
        out.push_back(off);
    }
    if (out.empty()) { reason = "empty <Offsets> block"; return false; }
    for (size_t i = 0; i < out.size() / 2; ++i) {
        int64_t tmp = out[i];
        out[i] = out[out.size() - 1 - i];
        out[out.size() - 1 - i] = tmp;
    }
    return true;
}

// Parse a table address: either a hex number, or "module"+HEX / module+HEX.
enum class AddrKind { Absolute, Relative, Unsupported };
AddrKind parse_ct_address(std::string_view text, uintptr_t& value, std::wstring& module) {
    std::string_view t = trim(text);
    if (t.empty()) return AddrKind::Unsupported;
    if (t.front() == '[' || t.find('[') != std::string_view::npos) return AddrKind::Unsupported;

    if (t.front() == '"') {
        size_t close = t.find('"', 1);
        if (close == std::string_view::npos) return AddrKind::Unsupported;
        std::string name(t.substr(1, close - 1));
        std::string_view rest = trim(t.substr(close + 1));
        if (rest.empty() || rest.front() != '+') return AddrKind::Unsupported;
        uintptr_t rva = 0;
        if (!parse_hex(rest.substr(1), rva)) return AddrKind::Unsupported;
        module = widen_ascii(name);
        value = rva;
        return AddrKind::Relative;
    }
    size_t plus = t.find('+');
    if (plus != std::string_view::npos) {
        std::string_view left = trim(t.substr(0, plus));
        bool leftIsHex = !left.empty();
        for (char c : left) if (!std::isxdigit((unsigned char)c)) { leftIsHex = false; break; }
        if (!leftIsHex) {
            // Only treat as module+RVA when the left side looks like a module name (has a dot, e.g. game.exe)
            // OR has no brackets. Wait: preserve existing ADR-043 behavior for module+HEX!
            uintptr_t rva = 0;
            if (!parse_hex(t.substr(plus + 1), rva)) return AddrKind::Unsupported;
            module = widen_ascii(std::string(left));
            value = rva;
            return AddrKind::Relative;
        }
        return AddrKind::Unsupported;
    }
    uintptr_t abs = 0;
    if (!parse_hex(t, abs)) return AddrKind::Unsupported;
    value = abs;
    return AddrKind::Absolute;
}

// Tier 2B (ADR-065): Recognize dynamic symbol expressions that could not be
// imported as static module+RVA or fixed hex addresses:
//   - player_ptr                    (with or without <Offsets>)
//   - [player_ptr]+0x4 / [player_ptr+4]
//   - player_ptr+0x4                (when symbol has no '.' module extension)
bool parse_ct_dynamic_symbol(std::string_view addrRaw, bool hasOffsets,
                             const std::vector<int64_t>& offsets,
                             std::string& outSymbol, int64_t& outOffset, bool& outDeref) {
    std::string_view t = trim(addrRaw);
    if (t.empty() || t.size() > 128) return false;
    outDeref = hasOffsets;
    outOffset = 0;

    // Form 1: [sym]+off or [sym+off] or [sym]
    if (t.front() == '[') {
        size_t rb = t.find(']');
        if (rb == std::string_view::npos) return false;
        outDeref = true;
        std::string_view inside = trim(t.substr(1, rb - 1));
        std::string_view after  = trim(t.substr(rb + 1));
        size_t inOp = inside.find_first_of("+-");
        if (inOp != std::string_view::npos && after.empty()) {
            std::string_view sym = trim(inside.substr(0, inOp));
            if (!is_valid_symbol_name(sym)) return false;
            int64_t off = 0;
            if (!parse_signed_hex(inside.substr(inOp), off)) return false;
            outSymbol = std::string(sym);
            outOffset = off;
            return true;
        }
        if (!is_valid_symbol_name(inside)) return false;
        outSymbol = std::string(inside);
        if (!after.empty()) {
            if (after.front() != '+' && after.front() != '-') return false;
            int64_t off = 0;
            if (!parse_signed_hex(after, off)) return false;
            outOffset = off;
        } else if (!offsets.empty()) {
            outOffset = offsets.back();
        }
        return true;
    }

    // Form 2: bare symbol name (e.g. "player_ptr", "g_speed")
    if (is_valid_symbol_name(t)) {
        outSymbol = std::string(t);
        outOffset = offsets.empty() ? 0 : offsets.back();
        return true;
    }

    // Form 3: sym+hex / sym-hex where sym has no '.' (not a module like game.exe)
    size_t op = t.find_first_of("+-");
    if (op != std::string_view::npos) {
        std::string_view sym = trim(t.substr(0, op));
        if (sym.find('.') == std::string_view::npos && is_valid_symbol_name(sym)) {
            int64_t off = 0;
            if (!parse_signed_hex(t.substr(op), off)) return false;
            outSymbol = std::string(sym);
            outOffset = off;
            return true;
        }
    }
    return false;
}

// Safe, bounded comment stripper: strips // line comments and /* ... */ block
// comments while respecting quoted strings (so module names or patterns inside
// quotes are never mangled). Preserves newlines for line-oriented parsing.
std::string strip_aa_comments(std::string_view src) {
    if (src.size() > kCtMaxScriptBytes) src = src.substr(0, kCtMaxScriptBytes);
    std::string out;
    out.reserve(src.size());
    bool inStr = false;
    char quoteCh = 0;
    size_t i = 0;
    while (i < src.size()) {
        char c = src[i];
        if (inStr) {
            out.push_back(c);
            if (c == quoteCh) inStr = false;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'') {
            inStr = true;
            quoteCh = c;
            out.push_back(c);
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            i += 2;
            while (i < src.size() && src[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) {
                if (src[i] == '\n') out.push_back('\n');
                ++i;
            }
            if (i + 1 < src.size()) i += 2;
            else break;
            continue;
        }
        out.push_back(c);
        ++i;
    }
    return out;
}

// Split a directive argument list respecting quotes: aobscanmodule(sym, "mod.exe", AA BB ??)
std::vector<std::string> split_args(std::string_view args) {
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < args.size() && parts.size() < 8) {
        while (i < args.size() && std::isspace((unsigned char)args[i])) ++i;
        if (i >= args.size()) break;
        std::string cur;
        bool inQ = false;
        char qCh = 0;
        while (i < args.size()) {
            char c = args[i];
            if (inQ) {
                if (c == qCh) inQ = false;
                else cur.push_back(c);
                ++i;
            } else if (c == '"' || c == '\'') {
                inQ = true;
                qCh = c;
                ++i;
            } else if (c == ',') {
                ++i;
                break;
            } else {
                cur.push_back(c);
                ++i;
            }
        }
        parts.push_back(std::string(trim(cur)));
    }
    return parts;
}

struct ExtractedAobDir {
    std::string symbol;
    std::string module;
    std::string pattern;
};

// Extract all aobscan / aobscanmodule / aobscanregion directives from comment-stripped script.
std::vector<ExtractedAobDir> extract_aob_directives(const std::string& clean) {
    std::vector<ExtractedAobDir> out;
    const std::string low = lower(clean);
    size_t pos = 0;
    while (pos < low.size() && out.size() < 64) {
        size_t at = low.find("aobscan", pos);
        if (at == std::string::npos) break;
        if (at > 0 && is_ident_char(low[at - 1])) { pos = at + 7; continue; }
        size_t lp = low.find('(', at);
        if (lp == std::string::npos) break;
        std::string_view kind = trim(std::string_view(low).substr(at, lp - at));
        size_t rp = clean.find(')', lp + 1);
        if (rp == std::string::npos) break;
        pos = rp + 1;

        std::vector<std::string> args = split_args(std::string_view(clean).substr(lp + 1, rp - lp - 1));
        std::string sym, mod, rawPat;
        if (kind == "aobscanmodule" && args.size() == 3) {
            sym = args[0]; mod = args[1]; rawPat = args[2];
        } else if (kind == "aobscan" && args.size() == 2) {
            sym = args[0]; rawPat = args[1];
        } else if (kind == "aobscanregion" && args.size() == 4) {
            sym = args[0]; rawPat = args[3];
        } else {
            continue;
        }
        std::string normPat;
        if (!sym.empty() && ct_normalize_aob(rawPat, normPat, 4)) {
            out.push_back({sym, mod, normPat});
        }
    }
    return out;
}

// Count pure NOP bytes written by a line ("nop" -> 1, "db 90 90 90" -> 3).
// Returns >0 if the line is strictly NOP bytes, 0 if empty/harmless, -1 if non-NOP code.
int parse_pure_nop_line(std::string_view line) {
    std::string_view t = trim(line);
    if (t.empty()) return 0;
    std::string low = lower(std::string(t));

    // Harmless AA directives allowed in pure AOB-NOP scripts:
    if (low.rfind("aobscan", 0) == 0 ||
        low.rfind("registersymbol(", 0) == 0 ||
        low.rfind("unregistersymbol(", 0) == 0 ||
        low.rfind("label(", 0) == 0 ||
        low.rfind("assert(", 0) == 0 ||
        low.rfind("define(", 0) == 0 ||
        low.rfind("fullaccess(", 0) == 0) {
        return 0;
    }

    if (low == "nop") return 1;

    // "db 90 90 ..." (only 0x90 bytes permitted for Tier 1 AOB NOP)
    if (low.size() > 3 && low.rfind("db", 0) == 0 && std::isspace((unsigned char)low[2])) {
        std::string_view rest = trim(std::string_view(low).substr(2));
        int count = 0;
        size_t i = 0;
        while (i < rest.size()) {
            while (i < rest.size() && (std::isspace((unsigned char)rest[i]) || rest[i] == ',')) ++i;
            if (i >= rest.size()) break;
            size_t tokStart = i;
            while (i < rest.size() && !std::isspace((unsigned char)rest[i]) && rest[i] != ',') ++i;
            std::string_view tok = rest.substr(tokStart, i - tokStart);
            if (tok == "90" || tok == "0x90") {
                ++count;
                if (count > 32) return -1;
            } else {
                return -1;
            }
        }
        return count > 0 ? count : -1;
    }

    return -1; // Any other instruction/directive (jmp, mov, alloc, call, etc.)
}

// Strict Tier 1 gate: returns true ONLY if the script is a single-site, offset-0
// pure AOB-NOP patch with no {$lua}, no alloc, and no non-NOP instructions.
bool try_extract_tier1_aob_nop(const std::string& label, const std::string& clean,
                               const std::vector<ExtractedAobDir>& aobs,
                               bool hasLua, bool hasAlloc, CtAobNopCheat& out) {
    if (hasLua || hasAlloc || aobs.size() != 1) return false;
    const std::string low = lower(clean);
    size_t enPos = low.find("[enable]");
    if (enPos == std::string::npos) return false;
    size_t disPos = low.find("[disable]", enPos + 8);
    std::string_view enableSec = (disPos == std::string::npos)
        ? std::string_view(clean).substr(enPos + 8)
        : std::string_view(clean).substr(enPos + 8, disPos - (enPos + 8));

    const std::string wantLabel = lower(aobs[0].symbol) + ":";
    bool insideTargetLabel = false;
    bool sawTargetLabel = false;
    int nopBytes = 0;

    size_t pos = 0;
    while (pos < enableSec.size()) {
        size_t nl = enableSec.find('\n', pos);
        std::string_view line = trim(enableSec.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        pos = (nl == std::string_view::npos) ? enableSec.size() : nl + 1;
        if (line.empty()) continue;

        std::string lowLine = lower(std::string(line));
        if (lowLine.back() == ':') {
            if (lowLine == wantLabel) {
                insideTargetLabel = true;
                sawTargetLabel = true;
                continue;
            }
            // Any other label (including sym+offset:) disqualifies Tier 1 (demote to Tier 2).
            return false;
        }

        int n = parse_pure_nop_line(line);
        if (n < 0) return false;
        if (n > 0) {
            if (!insideTargetLabel) return false;
            nopBytes += n;
            if (nopBytes > 32) return false;
        }
    }

    if (!sawTargetLabel || nopBytes < 1 || nopBytes > 32) return false;
    out.description = label;
    out.symbol = aobs[0].symbol;
    out.module = aobs[0].module;
    out.aobPattern = aobs[0].pattern;
    out.nopLength = nopBytes;
    return true;
}

void add_blueprint_dedup(std::vector<CtBlueprintAob>& list, const ExtractedAobDir& dir,
                         const std::string& usedBy, bool hasLua, bool hasAlloc) {
    const std::string modLow = lower(dir.module);
    for (auto& bp : list) {
        if (bp.aobPattern == dir.pattern && lower(bp.module) == modLow) {
            if (bp.usedBy.size() < 16 &&
                std::find(bp.usedBy.begin(), bp.usedBy.end(), usedBy) == bp.usedBy.end()) {
                bp.usedBy.push_back(usedBy);
            }
            bp.hasLua = bp.hasLua || hasLua;
            bp.hasAlloc = bp.hasAlloc || hasAlloc;
            return;
        }
    }
    if (list.size() >= kCtMaxBlueprints) return;
    CtBlueprintAob bp;
    bp.symbol = dir.symbol;
    bp.module = dir.module;
    bp.aobPattern = dir.pattern;
    bp.usedBy.push_back(usedBy);
    bp.hasLua = hasLua;
    bp.hasAlloc = hasAlloc;
    list.push_back(std::move(bp));
}

} // namespace

bool ct_normalize_aob(std::string_view raw, std::string& out, size_t minFixed) {
    out.clear();
    size_t fixedCount = 0;
    size_t totalBytes = 0;
    size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() && std::isspace((unsigned char)raw[i])) ++i;
        if (i >= raw.size()) break;
        size_t start = i;
        while (i < raw.size() && !std::isspace((unsigned char)raw[i])) ++i;
        std::string_view tok = raw.substr(start, i - start);
        if (totalBytes >= 128) return false;

        if (tok == "?" || tok == "??" || tok == "*" || tok == "**" ||
            tok == "x" || tok == "X" || tok == "xx" || tok == "XX") {
            if (!out.empty()) out.push_back(' ');
            out += "??";
            ++totalBytes;
        } else if (tok.size() == 2 &&
                   std::isxdigit((unsigned char)tok[0]) &&
                   std::isxdigit((unsigned char)tok[1])) {
            if (!out.empty()) out.push_back(' ');
            out.push_back((char)std::toupper((unsigned char)tok[0]));
            out.push_back((char)std::toupper((unsigned char)tok[1]));
            ++fixedCount;
            ++totalBytes;
        } else {
            return false;
        }
    }
    return totalBytes > 0 && fixedCount >= minFixed;
}

int ct_type_index(const std::string& variableType) noexcept {
    const std::string v = lower(std::string(trim(variableType)));
    if (v == "byte") return 0;
    if (v == "2 bytes") return 1;
    if (v == "4 bytes") return 2;
    if (v == "8 bytes") return 3;
    if (v == "float") return 4;
    if (v == "double") return 5;
    return -1;
}

CtImportResult parse_ct(const std::string& xml) {
    CtImportResult result;
    if (xml.find("<CheatTable") == std::string::npos && xml.find("<CheatEntries") == std::string::npos) {
        result.error = "this is not a supported .CT table (no CheatTable element)";
        return result;
    }

    size_t pos = 0;
    for (;;) {
        size_t start = xml.find("<CheatEntry", pos);
        if (start == std::string::npos) break;
        size_t openEnd = xml.find('>', start);
        if (openEnd == std::string::npos) break;
        size_t close = xml.find("</CheatEntry>", openEnd + 1);
        if (close == std::string::npos) break;
        // Handle nested <CheatEntry> groups cleanly: if another <CheatEntry
        // opens before this </CheatEntry>, slice only up to the nested child's
        // <CheatEntries> (the parent's own header/script) and advance `pos`
        // to the nested child so every child entry is visited!
        size_t nested = xml.find("<CheatEntry", openEnd + 1);
        std::string_view block;
        if (nested != std::string::npos && nested < close) {
            block = std::string_view(xml.data() + start, nested - start);
            pos = nested;
        } else {
            block = std::string_view(xml.data() + start, (close + 13) - start);
            pos = close + 13;
        }
        ++result.entries;

        // Skip pure group headers with no address and no script.
        if (trim(element(block, "GroupHeader")) == "1" &&
            element(block, "AssemblerScript").empty() &&
            element(block, "Address").empty()) {
            continue;
        }

        const std::string desc = unquote(element(block, "Description"));
        const std::string label = desc.empty() ? ("ct entry " + std::to_string(result.entries)) : desc;

        // ── Tier 1 & Tier 2A: <AssemblerScript> entries (ADR-065) ───────────
        const std::string_view rawScript = element(block, "AssemblerScript");
        if (!rawScript.empty()) {
            const std::string unescaped = xml_unescape(rawScript.substr(0, std::min(rawScript.size(), kCtMaxScriptBytes)));
            const std::string clean = strip_aa_comments(unescaped);
            const std::string lowClean = lower(clean);
            const bool hasLua   = lowClean.find("{$lua}") != std::string::npos;
            const bool hasAlloc = lowClean.find("alloc(") != std::string::npos ||
                                  lowClean.find("globalalloc(") != std::string::npos;
            const auto aobs = extract_aob_directives(clean);

            CtAobNopCheat nopCheat;
            if (result.aobNops.size() < kCtMaxAobNops &&
                try_extract_tier1_aob_nop(label, clean, aobs, hasLua, hasAlloc, nopCheat)) {
                result.aobNops.push_back(std::move(nopCheat));
                ++result.importedAobNop;
                continue;
            }

            for (const auto& d : aobs) {
                add_blueprint_dedup(result.blueprints, d, label, hasLua, hasAlloc);
            }
            ++result.skippedScript;
            if (!aobs.empty()) {
                result.notes.push_back(label + ": complex AA script - " + std::to_string(aobs.size()) +
                                       " AOB blueprint(s) extracted (not auto-executed)");
            } else {
                result.notes.push_back(label + ": auto-assembler script - not imported, rewrite for Auto Asm");
            }
            continue;
        }

        const std::string_view offsetsXml = element(block, "Offsets");
        const bool hasOffsets = !offsetsXml.empty();

        const std::string typeText(element(block, "VariableType"));
        const int type = ct_type_index(typeText);
        if (type < 0) {
            if (hasOffsets) ++result.skippedPointer;
            else ++result.skippedOther;
            result.notes.push_back(label + ": unsupported type '" + typeText + "'");
            continue;
        }

        const std::string_view addrView = element(block, "Address");
        uintptr_t value = 0;
        std::wstring module;
        const AddrKind kind = parse_ct_address(addrView, value, module);
        if (kind == AddrKind::Unsupported) {
            // Tier 2B: check if this is a dynamic script symbol (e.g. player_ptr + 0xC).
            std::vector<int64_t> symOffsets;
            std::string offReason;
            bool offsetsOk = !hasOffsets || parse_ct_offsets(offsetsXml, symOffsets, offReason);
            std::string symName;
            int64_t symOff = 0;
            bool symDeref = false;
            if (offsetsOk && result.symbolFields.size() < kCtMaxSymbolFields &&
                parse_ct_dynamic_symbol(addrView, hasOffsets, symOffsets, symName, symOff, symDeref)) {
                result.symbolFields.push_back({symName, label, type, symOff, symDeref});
                if (hasOffsets) ++result.skippedPointer;
                else ++result.skippedOther;
                result.notes.push_back(label + ": dynamic symbol '" + symName + "' extracted as Struct blueprint");
                continue;
            }
            if (hasOffsets) ++result.skippedPointer;
            else ++result.skippedOther;
            result.notes.push_back(label + ": address could not be represented");
            continue;
        }

        if (kind == AddrKind::Absolute && value == 0) {
            ++result.skippedOther;
            result.notes.push_back(label + ": placeholder address 0 skipped");
            continue;
        }
        CtCheat cheat;
        cheat.description = label;
        cheat.type = type;
        cheat.moduleRelative = kind == AddrKind::Relative;
        cheat.module = module;
        cheat.value = value;
        if (hasOffsets) {
            if (!cheat.moduleRelative) {
                ++result.skippedPointer;
                result.notes.push_back(label + ": pointer chain requires a module+offset base (fixed-address pointer skipped)");
                continue;
            }
            std::string offReason;
            if (!parse_ct_offsets(offsetsXml, cheat.offsets, offReason)) {
                ++result.skippedPointer;
                result.notes.push_back(label + ": pointer chain skipped (" + offReason + ")");
                continue;
            }
            cheat.isPointer = true;
            ++result.importedPointer;
        }
        result.cheats.push_back(std::move(cheat));
        ++result.imported;
    }
    return result;
}

} // namespace hx
