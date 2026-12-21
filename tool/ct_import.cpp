#include "ct_import.hpp"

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
    // Ensure the next char is '>' or whitespace (so "<AddressX" does not match).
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

// The format wraps descriptions in quotes: "Ammo". Strip one matching pair.
std::string unquote(std::string_view s) {
    std::string t(trim(s));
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
    // Reverse XML bottom-to-top order into base-to-leaf dereference order.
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
    // Reject pointer/base expressions like [rbx+10] or 0040+1C; too ambiguous to import.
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
    // module+HEX without quotes (e.g. game.exe+1A2B), but only when the part before
    // '+' is not pure hex (otherwise it is a numeric expression we will not guess).
    size_t plus = t.find('+');
    if (plus != std::string_view::npos) {
        std::string_view left = trim(t.substr(0, plus));
        bool leftIsHex = !left.empty();
        for (char c : left) if (!std::isxdigit((unsigned char)c)) { leftIsHex = false; break; }
        if (!leftIsHex) {
            uintptr_t rva = 0;
            if (!parse_hex(t.substr(plus + 1), rva)) return AddrKind::Unsupported;
            module = widen_ascii(std::string(left));
            value = rva;
            return AddrKind::Relative;
        }
        return AddrKind::Unsupported;   // hex+hex arithmetic: not imported
    }
    uintptr_t abs = 0;
    if (!parse_hex(t, abs)) return AddrKind::Unsupported;
    value = abs;
    return AddrKind::Absolute;
}

} // namespace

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
        size_t end = xml.find("</CheatEntry>", start);
        if (end == std::string::npos) break;
        end += std::string("</CheatEntry>").size();
        const std::string_view block(xml.data() + start, end - start);
        pos = end;
        ++result.entries;

        const std::string desc = unquote(element(block, "Description"));
        const std::string label = desc.empty() ? ("ct entry " + std::to_string(result.entries)) : desc;

        // External auto-assembler scripts are never auto-converted or executed.
        if (!element(block, "AssemblerScript").empty()) {
            ++result.skippedScript;
            result.notes.push_back(label + ": auto-assembler script - not imported, rewrite for Auto Asm");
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
        uintptr_t value = 0;
        std::wstring module;
        const AddrKind kind = parse_ct_address(element(block, "Address"), value, module);
        if (kind == AddrKind::Unsupported) {
            if (hasOffsets) ++result.skippedPointer;
            else ++result.skippedOther;
            result.notes.push_back(label + ": address could not be represented");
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

    if (result.entries == 0) {
        result.error = "no CheatEntry elements found";
    }
    return result;
}

} // namespace hx
