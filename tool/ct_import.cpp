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
    if (gt > at && block[gt - 1] == '/') return {};
    const std::string close = "</" + std::string(tag) + ">";
    size_t end = block.find(close, gt);
    if (end == std::string_view::npos) return {};
    return block.substr(gt + 1, end - gt - 1);
}

std::string xml_unescape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            if (s.substr(i, 4) == "&lt;")   { out.push_back('<');  i += 3; continue; }
            if (s.substr(i, 4) == "&gt;")   { out.push_back('>');  i += 3; continue; }
            if (s.substr(i, 5) == "&amp;")  { out.push_back('&');  i += 4; continue; }
            if (s.substr(i, 6) == "&quot;") { out.push_back('"');  i += 5; continue; }
            if (s.substr(i, 6) == "&apos;") { out.push_back('\''); i += 5; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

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
    return true;
}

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

// Parse a static table address: hex number, "module"+HEX, or module.ext+HEX.
// ADR-066: reject empty left ("+4") and unquoted non-module symbols ("pPlayer+8")
// so dynamic script symbols route cleanly to Tier 2B instead of fake unresolved modules.
enum class AddrKind { Absolute, Relative, Unsupported };
AddrKind parse_ct_address(std::string_view text, uintptr_t& value, std::wstring& module) {
    std::string_view t = trim(text);
    if (t.empty()) return AddrKind::Unsupported;
    if (t.front() == '[' || t.find('[') != std::string_view::npos) return AddrKind::Unsupported;
    if (t.front() == '+' || t.front() == '-') return AddrKind::Unsupported;

    if (t.front() == '"') {
        size_t close = t.find('"', 1);
        if (close == std::string_view::npos) return AddrKind::Unsupported;
        std::string name(t.substr(1, close - 1));
        if (name.empty()) return AddrKind::Unsupported;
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
        if (left.empty()) return AddrKind::Unsupported;
        bool leftIsHex = true;
        for (char c : left) if (!std::isxdigit((unsigned char)c)) { leftIsHex = false; break; }
        // Require a dot (e.g. game.exe, engine.dll) for unquoted module+RVA so
        // script symbols like pPlayer+0x8 or bCureParasite+1 route to Symbol Structs.
        if (!leftIsHex && left.find('.') != std::string_view::npos) {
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

bool parse_ct_dynamic_symbol(std::string_view addrRaw, bool hasOffsets,
                             const std::vector<int64_t>& offsets,
                             std::string& outSymbol, int64_t& outOffset, bool& outDeref) {
    std::string_view t = trim(addrRaw);
    if (t.empty() || t.size() > 128) return false;
    outDeref = hasOffsets;
    outOffset = 0;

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

    if (is_valid_symbol_name(t)) {
        outSymbol = std::string(t);
        outOffset = offsets.empty() ? 0 : offsets.back();
        return true;
    }

    size_t op = t.find_first_of("+-");
    if (op != std::string_view::npos && op > 0) {
        std::string_view sym = trim(t.substr(0, op));
        if (sym.find('.') == std::string_view::npos && is_valid_symbol_name(sym)) {
            int64_t off = 0;
            if (!parse_signed_hex(t.substr(op), off)) return false;
            outSymbol = std::string(sym);
            outOffset = offsets.empty() ? off : (off + offsets.back());
            return true;
        }
    }
    return false;
}

// Safe, bounded comment stripper for AA scripts (preserves quoted strings).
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
            if (c == '\\' && i + 1 < src.size()) { out.push_back(src[++i]); }
            else if (c == quoteCh) inStr = false;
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
                if (c == '\\' && i + 1 < args.size()) { cur.push_back(args[++i]); ++i; }
                else if (c == qCh) { inQ = false; ++i; }
                else { cur.push_back(c); ++i; }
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

// Bounded linear scanner for aobscan / aobscanmodule / aobscanregion (no regex).
// Works on both AA scripts and Lua text (including long-bracket [==[...]==] strings).
std::vector<ExtractedAobDir> extract_aob_directives(std::string_view text, size_t maxBytes) {
    if (text.size() > maxBytes) text = text.substr(0, maxBytes);
    std::vector<ExtractedAobDir> out;
    std::string clean = strip_aa_comments(text);
    const std::string low = lower(clean);
    size_t pos = 0;
    while (pos < low.size() && out.size() < 64) {
        size_t at = low.find("aobscan", pos);
        if (at == std::string::npos) break;
        if (at > 0 && is_ident_char(low[at - 1])) { pos = at + 7; continue; }
        size_t lp = low.find('(', at);
        if (lp == std::string::npos || lp - at > 24) { pos = at + 7; continue; }
        std::string_view kind = trim(std::string_view(low).substr(at, lp - at));
        size_t rp = clean.find(')', lp + 1);
        if (rp == std::string::npos || rp - lp > 512) { pos = lp + 1; continue; }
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

// Bounded linear Lua AOB miner (ADR-066 Tier 3, zero regex, never executes Lua):
// Strips Lua -- / --[[...]] comments, extracts embedded AA aobscan* directives,
// Lua AOBScanModule("mod", "pat") / AOBScan("pat"), and standalone Lua string
// literals ("...", '...', [==[...]==]) that normalize to valid >=6-byte AOBs.
std::vector<ExtractedAobDir> extract_lua_aobs(std::string_view text, size_t maxBytes) {
    if (text.size() > maxBytes) text = text.substr(0, maxBytes);
    std::vector<ExtractedAobDir> out;

    // Single linear pass: collect non-comment code (for AA directives) and string literals.
    struct LuaLit {
        std::string value;
        std::string hintSym;
        std::string hintMod;
    };
    std::string noComments;
    noComments.reserve(text.size());
    std::vector<LuaLit> lits;

    auto match_long_open = [&](size_t p, size_t& eqCount) -> bool {
        if (p >= text.size() || text[p] != '[') return false;
        size_t q = p + 1;
        while (q < text.size() && text[q] == '=') ++q;
        if (q < text.size() && text[q] == '[') {
            eqCount = q - (p + 1);
            return true;
        }
        return false;
    };

    auto find_long_close = [&](size_t start, size_t eqCount) -> size_t {
        size_t p = start;
        while (p < text.size()) {
            if (text[p] == ']') {
                size_t q = p + 1;
                size_t eq = 0;
                while (q < text.size() && text[q] == '=' && eq < eqCount) { ++q; ++eq; }
                if (eq == eqCount && q < text.size() && text[q] == ']') return p;
            }
            ++p;
        }
        return std::string_view::npos;
    };

    auto extract_lhs_ident = [&](const std::string& buf) -> std::string {
        size_t end = buf.size();
        while (end > 0 && std::isspace((unsigned char)buf[end - 1])) --end;
        if (end > 0 && (buf[end - 1] == '=' || buf[end - 1] == '(' || buf[end - 1] == ',')) {
            --end;
            while (end > 0 && std::isspace((unsigned char)buf[end - 1])) --end;
            size_t start = end;
            while (start > 0 && is_ident_char(buf[start - 1])) --start;
            if (end > start) {
                std::string id = buf.substr(start, end - start);
                std::string lo = lower(id);
                if (lo != "aobscan" && lo != "aobscanmodule" && lo != "local" && lo != "return")
                    return id;
            }
        }
        return {};
    };

    std::string prevQuoted;
    size_t i = 0;
    while (i < text.size()) {
        // Lua comment: -- or --[==[ ... ]==]
        if (text[i] == '-' && i + 1 < text.size() && text[i + 1] == '-') {
            size_t eq = 0;
            if (match_long_open(i + 2, eq)) {
                size_t closeAt = find_long_close(i + 4 + eq, eq);
                if (closeAt == std::string_view::npos) break;
                i = closeAt + 2 + eq;
            } else {
                while (i < text.size() && text[i] != '\n') ++i;
            }
            noComments.push_back(' ');
            continue;
        }
        // Long-bracket string literal [==[ ... ]==]
        size_t eq = 0;
        if (match_long_open(i, eq)) {
            size_t bodyStart = i + 2 + eq;
            size_t closeAt = find_long_close(bodyStart, eq);
            if (closeAt == std::string_view::npos) break;
            std::string val(text.substr(bodyStart, closeAt - bodyStart));
            if (lits.size() < 256) lits.push_back({val, extract_lhs_ident(noComments), ""});
            noComments.append(val);
            i = closeAt + 2 + eq;
            continue;
        }
        // Quoted string literal "..." or '...'
        if (text[i] == '"' || text[i] == '\'') {
            char q = text[i++];
            size_t start = i;
            std::string val;
            while (i < text.size() && text[i] != q) {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    val.push_back(text[i + 1]);
                    i += 2;
                } else {
                    val.push_back(text[i++]);
                }
            }
            if (i < text.size() && text[i] == q) ++i;
            std::string modHint;
            if (!prevQuoted.empty() && prevQuoted.find('.') != std::string::npos && prevQuoted.size() < 64) {
                // Check if the immediate context is AOBScanModule("mod.exe", "pat")
                size_t look = noComments.size() > 64 ? noComments.size() - 64 : 0;
                if (lower(noComments.substr(look)).find("aobscanmodule") != std::string::npos)
                    modHint = prevQuoted;
            }
            if (lits.size() < 256) lits.push_back({val, extract_lhs_ident(noComments), modHint});
            prevQuoted = val;
            noComments.push_back(q);
            noComments.append(text.substr(start, (i > start ? i - start - 1 : 0)));
            noComments.push_back(q);
            continue;
        }
        noComments.push_back(text[i++]);
    }

    // First extract any embedded AA aobscan/aobscanmodule/aobscanregion directives.
    out = extract_aob_directives(noComments, maxBytes);

    // Next check all Lua string literals that normalize to >= 6-byte AOBs (>= 4 concrete bytes).
    size_t litIdx = 0;
    for (const auto& lit : lits) {
        if (out.size() >= 64) break;
        std::string norm;
        if (!ct_normalize_aob(lit.value, norm, 4)) continue;
        // Count tokens: require at least 6 bytes to avoid accidental short hex strings.
        size_t tokCount = 1;
        for (char c : norm) if (c == ' ') ++tokCount;
        if (tokCount < 6) continue;
        std::string sym = lit.hintSym.empty() ? ("lua_aob_" + std::to_string(++litIdx)) : lit.hintSym;
        out.push_back({sym, lit.hintMod, norm});
    }
    return out;
}

// Parse a pure concrete hex byte list ("db 90 90", "db EB 10", "nop").
// Returns: 1 if appended concrete bytes, 0 if harmless directive/empty, -1 if unsupported code.
int parse_pure_bytes_line(std::string_view line, std::vector<uint8_t>& outBytes, bool allowNonNop) {
    std::string_view t = trim(line);
    if (t.empty()) return 0;
    std::string low = lower(std::string(t));

    if (low.rfind("aobscan", 0) == 0 ||
        low.rfind("registersymbol(", 0) == 0 ||
        low.rfind("unregistersymbol(", 0) == 0 ||
        low.rfind("label(", 0) == 0 ||
        low.rfind("assert(", 0) == 0 ||
        low.rfind("define(", 0) == 0 ||
        low.rfind("fullaccess(", 0) == 0) {
        return 0;
    }

    if (low == "nop") {
        if (outBytes.size() >= 32) return -1;
        outBytes.push_back(0x90);
        return 1;
    }

    if (low.size() > 3 && low.rfind("db", 0) == 0 && std::isspace((unsigned char)low[2])) {
        std::string_view rest = trim(std::string_view(low).substr(2));
        int added = 0;
        size_t i = 0;
        while (i < rest.size()) {
            while (i < rest.size() && (std::isspace((unsigned char)rest[i]) || rest[i] == ',')) ++i;
            if (i >= rest.size()) break;
            size_t tokStart = i;
            while (i < rest.size() && !std::isspace((unsigned char)rest[i]) && rest[i] != ',') ++i;
            std::string_view tok = rest.substr(tokStart, i - tokStart);
            if (tok.size() > 2 && tok[0] == '0' && tok[1] == 'x') tok.remove_prefix(2);
            if (tok.size() != 2 || !std::isxdigit((unsigned char)tok[0]) || !std::isxdigit((unsigned char)tok[1]))
                return -1;
            uint8_t b = (uint8_t)std::strtoul(std::string(tok).c_str(), nullptr, 16);
            if (!allowNonNop && b != 0x90) return -1;
            if (outBytes.size() >= 32) return -1;
            outBytes.push_back(b);
            ++added;
        }
        return added > 0 ? 1 : -1;
    }

    return -1;
}

// Parse a label line ("sym:" or "sym+4:"). Returns true if it matches `wantSym`
// with offset in [0..64].
bool parse_target_label_line(std::string_view lowLine, const std::string& wantSymLow, int& outOffset) {
    if (lowLine.empty() || lowLine.back() != ':') return false;
    std::string_view body = trim(lowLine.substr(0, lowLine.size() - 1));
    if (body == wantSymLow) { outOffset = 0; return true; }
    if (body.size() > wantSymLow.size() + 1 &&
        body.substr(0, wantSymLow.size()) == wantSymLow &&
        body[wantSymLow.size()] == '+') {
        uintptr_t off = 0;
        if (parse_hex(body.substr(wantSymLow.size() + 1), off) && off <= 64) {
            outOffset = (int)off;
            return true;
        }
    }
    return false;
}

// Parse bytes written under `wantSym[+off]:` inside an [ENABLE] or [DISABLE] section.
bool parse_section_single_site_bytes(std::string_view sec, const std::string& wantSymLow,
                                     bool allowNonNop, bool allowOffset,
                                     int& outOffset, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    outOffset = 0;
    bool insideLabel = false;
    bool sawLabel = false;
    size_t pos = 0;
    while (pos < sec.size()) {
        size_t nl = sec.find('\n', pos);
        std::string_view line = trim(sec.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        pos = (nl == std::string_view::npos) ? sec.size() : nl + 1;
        if (line.empty()) continue;
        std::string lowLine = lower(std::string(line));
        if (lowLine.back() == ':') {
            int off = 0;
            if (sawLabel || !parse_target_label_line(lowLine, wantSymLow, off)) return false;
            if (!allowOffset && off != 0) return false;
            outOffset = off;
            insideLabel = true;
            sawLabel = true;
            continue;
        }
        int r = parse_pure_bytes_line(line, outBytes, allowNonNop);
        if (r < 0) return false;
        if (r > 0 && !insideLabel) return false;
    }
    return sawLabel && !outBytes.empty() && outBytes.size() <= 32;
}

// Tier 1B: Pure offset-0 AOB-NOP script.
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

    int off = 0;
    std::vector<uint8_t> bytes;
    if (!parse_section_single_site_bytes(enableSec, lower(aobs[0].symbol),
                                         /*allowNonNop=*/false, /*allowOffset=*/false, off, bytes))
        return false;
    out.description = label;
    out.symbol = aobs[0].symbol;
    out.module = aobs[0].module;
    out.aobPattern = aobs[0].pattern;
    out.nopLength = (int)bytes.size();
    return true;
}

// Tier 1C (ADR-066): Pure non-NOP byte-patch (or sym+offset: patch) ONLY when
// [DISABLE] proves exact equal-length original bytes at the exact same offset.
bool try_extract_tier1_byte_patch(const std::string& label, const std::string& clean,
                                  const std::vector<ExtractedAobDir>& aobs,
                                  bool hasLua, bool hasAlloc, CtBytePatchCheat& out) {
    if (hasLua || hasAlloc || aobs.size() != 1) return false;
    const std::string low = lower(clean);
    size_t enPos = low.find("[enable]");
    if (enPos == std::string::npos) return false;
    size_t disPos = low.find("[disable]", enPos + 8);
    if (disPos == std::string::npos) return false; // [DISABLE] original-byte proof is mandatory!

    std::string_view enableSec  = std::string_view(clean).substr(enPos + 8, disPos - (enPos + 8));
    std::string_view disableSec = std::string_view(clean).substr(disPos + 9);

    const std::string symLow = lower(aobs[0].symbol);
    int enOff = 0, disOff = 0;
    std::vector<uint8_t> patchBytes, origBytes;
    if (!parse_section_single_site_bytes(enableSec, symLow, true, true, enOff, patchBytes)) return false;
    if (!parse_section_single_site_bytes(disableSec, symLow, true, true, disOff, origBytes)) return false;
    if (enOff != disOff || patchBytes.size() != origBytes.size() || patchBytes == origBytes) return false;

    out.description = label;
    out.symbol = aobs[0].symbol;
    out.module = aobs[0].module;
    out.aobPattern = aobs[0].pattern;
    out.siteOffset = enOff;
    out.patchBytes = std::move(patchBytes);
    out.origBytes = std::move(origBytes);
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

// Parent address frame for Tier 2 parent-relative child resolution (ADR-066).
struct ParentFrame {
    enum class Kind { None, ModuleRel, Absolute, Symbol };
    Kind kind = Kind::None;
    std::wstring module;
    uintptr_t baseAddr = 0;
    std::string symbol;
    int64_t symOffset = 0;
    bool symDeref = false;
};

// Recursively walk <CheatEntry> nodes with an explicit parent stack (depth <= kCtMaxXmlNesting).
void walk_ct_entries(const std::string& xml, size_t rangeStart, size_t rangeEnd,
                     const ParentFrame& parent, size_t depth,
                     size_t& totalLuaScanned, CtImportResult& result) {
    if (depth > kCtMaxXmlNesting) return;
    size_t pos = rangeStart;
    while (pos < rangeEnd) {
        size_t open = xml.find("<CheatEntry", pos);
        if (open == std::string::npos || open >= rangeEnd) break;
        size_t openEnd = xml.find('>', open);
        if (openEnd == std::string::npos || openEnd >= rangeEnd) break;

        // Find matching </CheatEntry> by balanced depth counting.
        size_t scan = openEnd + 1;
        int nest = 1;
        size_t closeTag = std::string::npos;
        while (scan < rangeEnd && nest > 0) {
            size_t nextOpen  = xml.find("<CheatEntry", scan);
            size_t nextClose = xml.find("</CheatEntry>", scan);
            if (nextClose == std::string::npos || nextClose >= rangeEnd) break;
            if (nextOpen != std::string::npos && nextOpen < nextClose && nextOpen < rangeEnd) {
                ++nest;
                scan = nextOpen + 11;
            } else {
                --nest;
                if (nest == 0) closeTag = nextClose;
                scan = nextClose + 13;
            }
        }
        if (closeTag == std::string::npos) break;
        pos = closeTag + 13;

        // Split this entry's own XML from its nested <CheatEntries> children.
        size_t childBlockStart = xml.find("<CheatEntries", openEnd + 1);
        size_t ownEnd = (childBlockStart != std::string::npos && childBlockStart < closeTag)
                        ? childBlockStart : closeTag;
        const std::string_view ownXml(xml.data() + open, ownEnd - open);
        ++result.entries;

        const std::string desc = unquote(element(ownXml, "Description"));
        const std::string label = desc.empty() ? ("ct entry " + std::to_string(result.entries)) : desc;
        const bool isGroupHeader = (trim(element(ownXml, "GroupHeader")) == "1");
        ParentFrame myFrame;

        // ── Tier 1B/1C & Tier 3: <AssemblerScript> ──────────────────────────
        const std::string_view rawScript = element(ownXml, "AssemblerScript");
        if (!rawScript.empty()) {
            const size_t cap = std::min(rawScript.size(), kCtMaxScriptBytes);
            const std::string unescaped = xml_unescape(rawScript.substr(0, cap));
            const std::string clean = strip_aa_comments(unescaped);
            const std::string lowClean = lower(clean);
            const bool hasLua   = lowClean.find("{$lua}") != std::string::npos;
            const bool hasAlloc = lowClean.find("alloc(") != std::string::npos ||
                                  lowClean.find("globalalloc(") != std::string::npos;
            std::vector<ExtractedAobDir> aobs;
            if (hasLua && totalLuaScanned < kCtMaxTotalLuaBytes) {
                const size_t rem = kCtMaxTotalLuaBytes - totalLuaScanned;
                const size_t take = std::min(unescaped.size(), std::min(rem, kCtMaxScriptBytes));
                totalLuaScanned += take;
                aobs = extract_lua_aobs(unescaped, take);
            } else {
                aobs = extract_aob_directives(clean, kCtMaxScriptBytes);
            }

            CtAobNopCheat nopCheat;
            CtBytePatchCheat bytePatch;
            if (result.aobNops.size() < kCtMaxAobNops &&
                try_extract_tier1_aob_nop(label, clean, aobs, hasLua, hasAlloc, nopCheat)) {
                result.aobNops.push_back(std::move(nopCheat));
                ++result.importedAobNop;
            } else if (result.bytePatches.size() < kCtMaxBytePatches &&
                       try_extract_tier1_byte_patch(label, clean, aobs, hasLua, hasAlloc, bytePatch)) {
                result.bytePatches.push_back(std::move(bytePatch));
                ++result.importedBytePatch;
            } else {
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
            }
        } else if (!(isGroupHeader && element(ownXml, "Address").empty())) {
            const std::string_view offsetsXml = element(ownXml, "Offsets");
            const bool hasOffsets = !offsetsXml.empty();
            const std::string typeText(element(ownXml, "VariableType"));
            const int type = ct_type_index(typeText);
            const std::string_view addrView = trim(element(ownXml, "Address"));

            // ADR-066 Correction 2: ONLY resolve against parent when child's
            // <Address> literally starts with '+' or '-'. Never add a group header's
            // address to independent children.
            bool handledRelativeChild = false;
            if (!addrView.empty() && (addrView.front() == '+' || addrView.front() == '-') &&
                parent.kind != ParentFrame::Kind::None && type >= 0) {
                int64_t relOff = 0;
                if (parse_signed_hex(addrView, relOff)) {
                    handledRelativeChild = true;
                    if (parent.kind == ParentFrame::Kind::ModuleRel && !hasOffsets) {
                        int64_t sum = (int64_t)parent.baseAddr + relOff;
                        if (sum >= 0) {
                            CtCheat cheat;
                            cheat.description = label;
                            cheat.type = type;
                            cheat.moduleRelative = true;
                            cheat.module = parent.module;
                            cheat.value = (uintptr_t)sum;
                            myFrame.kind = ParentFrame::Kind::ModuleRel;
                            myFrame.module = parent.module;
                            myFrame.baseAddr = cheat.value;
                            result.cheats.push_back(std::move(cheat));
                            ++result.imported;
                        }
                    } else if (parent.kind == ParentFrame::Kind::Symbol) {
                        if (result.symbolFields.size() < kCtMaxSymbolFields) {
                            int64_t totalOff = parent.symOffset + relOff;
                            result.symbolFields.push_back({parent.symbol, label, type, totalOff, parent.symDeref || hasOffsets});
                            myFrame.kind = ParentFrame::Kind::Symbol;
                            myFrame.symbol = parent.symbol;
                            myFrame.symOffset = totalOff;
                            myFrame.symDeref = parent.symDeref || hasOffsets;
                        }
                        ++result.skippedOther;
                        result.notes.push_back(label + ": relative child resolved onto symbol '" + parent.symbol + "'");
                    } else {
                        ++result.skippedOther;
                        result.notes.push_back(label + ": relative child address could not be resolved");
                    }
                }
            }

            if (!handledRelativeChild) {
                if (type < 0) {
                    if (hasOffsets) ++result.skippedPointer;
                    else ++result.skippedOther;
                    result.notes.push_back(label + ": unsupported type '" + typeText + "'");
                } else {
                    uintptr_t value = 0;
                    std::wstring module;
                    const AddrKind kind = parse_ct_address(addrView, value, module);
                    if (kind == AddrKind::Unsupported) {
                        std::vector<int64_t> symOffsets;
                        std::string offReason;
                        bool offsetsOk = !hasOffsets || parse_ct_offsets(offsetsXml, symOffsets, offReason);
                        std::string symName;
                        int64_t symOff = 0;
                        bool symDeref = false;
                        if (offsetsOk && result.symbolFields.size() < kCtMaxSymbolFields &&
                            parse_ct_dynamic_symbol(addrView, hasOffsets, symOffsets, symName, symOff, symDeref)) {
                            result.symbolFields.push_back({symName, label, type, symOff, symDeref});
                            myFrame.kind = ParentFrame::Kind::Symbol;
                            myFrame.symbol = symName;
                            myFrame.symOffset = symOff;
                            myFrame.symDeref = symDeref;
                            if (hasOffsets) ++result.skippedPointer;
                            else ++result.skippedOther;
                            result.notes.push_back(label + ": dynamic symbol '" + symName + "' extracted as Struct blueprint");
                        } else {
                            if (hasOffsets) ++result.skippedPointer;
                            else ++result.skippedOther;
                            result.notes.push_back(label + ": address could not be represented");
                        }
                    } else if (kind == AddrKind::Absolute && value == 0) {
                        ++result.skippedOther;
                        result.notes.push_back(label + ": placeholder address 0 skipped");
                    } else {
                        CtCheat cheat;
                        cheat.description = label;
                        cheat.type = type;
                        cheat.moduleRelative = kind == AddrKind::Relative;
                        cheat.module = module;
                        cheat.value = value;
                        bool okToAdd = true;
                        if (hasOffsets) {
                            if (!cheat.moduleRelative) {
                                ++result.skippedPointer;
                                result.notes.push_back(label + ": pointer chain requires a module+offset base (fixed-address pointer skipped)");
                                okToAdd = false;
                            } else {
                                std::string offReason;
                                if (!parse_ct_offsets(offsetsXml, cheat.offsets, offReason)) {
                                    ++result.skippedPointer;
                                    result.notes.push_back(label + ": pointer chain skipped (" + offReason + ")");
                                    okToAdd = false;
                                } else {
                                    cheat.isPointer = true;
                                    ++result.importedPointer;
                                }
                            }
                        }
                        if (okToAdd) {
                            if (!isGroupHeader) {
                                myFrame.kind = cheat.moduleRelative ? ParentFrame::Kind::ModuleRel : ParentFrame::Kind::Absolute;
                                myFrame.module = cheat.module;
                                myFrame.baseAddr = cheat.value;
                            }
                            result.cheats.push_back(std::move(cheat));
                            ++result.imported;
                        }
                    }
                }
            }
        }

        // Recurse into nested <CheatEntries> children with `myFrame` (empty for group headers).
        if (childBlockStart != std::string::npos && childBlockStart < closeTag) {
            walk_ct_entries(xml, childBlockStart, closeTag, isGroupHeader ? ParentFrame{} : myFrame,
                            depth + 1, totalLuaScanned, result);
        }
    }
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

    size_t totalLuaScanned = 0;
    walk_ct_entries(xml, 0, xml.size(), ParentFrame{}, 0, totalLuaScanned, result);

    // Tier 3 (ADR-066): Bounded linear AOB mining from top-level <LuaScript> (never executed).
    size_t luaStart = xml.find("<LuaScript");
    if (luaStart != std::string::npos && totalLuaScanned < kCtMaxTotalLuaBytes) {
        size_t gt = xml.find('>', luaStart);
        size_t luaEnd = (gt != std::string::npos) ? xml.find("</LuaScript>", gt + 1) : std::string::npos;
        if (gt != std::string::npos && luaEnd != std::string::npos && luaEnd > gt + 1) {
            const size_t rem = kCtMaxTotalLuaBytes - totalLuaScanned;
            const size_t take = std::min(luaEnd - (gt + 1), std::min(rem, kCtMaxScriptBytes));
            const std::string luaText = xml_unescape(std::string_view(xml.data() + gt + 1, take));
            const auto luaAobs = extract_lua_aobs(luaText, take);
            for (const auto& d : luaAobs) {
                add_blueprint_dedup(result.blueprints, d, "<LuaScript>", true, false);
            }
        }
    }
    return result;
}

} // namespace hx
