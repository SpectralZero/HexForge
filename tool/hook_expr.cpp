#include "hook_expr.hpp"

#include <cctype>
#include <cstdlib>

namespace hx {
namespace {

bool ishex(char c) { return std::isxdigit((unsigned char)c) != 0; }

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

uintptr_t parse_hex(const std::string& in, bool* ok) {
    std::string t = in;
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) t = t.substr(2);
    *ok = false;
    if (t.empty()) return 0;
    for (char c : t) if (!ishex(c)) return 0;
    *ok = true;
    return (uintptr_t)std::strtoull(t.c_str(), nullptr, 16);
}

std::string quote(const std::string& s) {
    std::string esc;
    for (char c : s) { if (c == '"' || c == '\\') esc.push_back('\\'); esc.push_back(c); }
    return "\"" + esc + "\"";
}

} // namespace

std::string hook_target_expr(const std::string& raw) {
    std::string s;
    for (char c : raw) if (!std::isspace((unsigned char)c)) s.push_back(c);
    if (s.empty()) return {};

    if (s.find('!') != std::string::npos) return quote(s);   // dll!func

    const size_t plus = s.find('+');
    if (plus != std::string::npos && plus > 0) {
        const std::string base = s.substr(0, plus);
        std::string off = s.substr(plus + 1);
        if (base.empty() || off.empty()) return {};
        if (off.size() > 2 && off[0] == '0' && (off[1] == 'x' || off[1] == 'X')) off = off.substr(2);
        for (char c : off) if (!ishex(c)) return {};

        bool numericBase = true;
        std::string baseDigits = base;
        if (base.size() > 2 && base[0] == '0' && (base[1] == 'x' || base[1] == 'X')) baseDigits = base.substr(2);
        for (char c : baseDigits) if (!ishex(c)) { numericBase = false; break; }

        std::string baseExpr = numericBase ? ("0x" + baseDigits) : ("umf.module_base(" + quote(base) + ")");
        return baseExpr + " + 0x" + off;
    }

    std::string digits = s;
    if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) digits = digits.substr(2);
    if (digits.empty()) return {};
    for (char c : digits) if (!ishex(c)) return {};
    // A digit-only token is treated as hex, matching the UI hint.
    return "0x" + digits;
}

uintptr_t resolve_addr_with_modules(const std::string& raw,
                                    const std::vector<NamedBase>& modules,
                                    std::string* err) {
    if (err) err->clear();
    std::string s;
    for (char c : raw) if (!std::isspace((unsigned char)c)) s.push_back(c);
    if (s.empty()) return 0;

    const size_t plus = s.find('+');
    if (plus != std::string::npos && plus > 0) {
        const std::string base = s.substr(0, plus);
        const std::string off  = s.substr(plus + 1);
        bool offOk = false;
        const uintptr_t offv = parse_hex(off, &offOk);
        if (!offOk) { if (err) *err = "offset is not hex"; return 0; }
        bool baseOk = false;
        const uintptr_t basev = parse_hex(base, &baseOk);
        if (baseOk) return basev + offv;
        const std::string want = lower(base);
        for (const auto& m : modules)
            if (lower(m.name) == want) return m.base + offv;
        if (err) *err = "module '" + base + "' is not loaded";
        return 0;
    }

    bool ok = false;
    return parse_hex(s, &ok);
}

} // namespace hx
