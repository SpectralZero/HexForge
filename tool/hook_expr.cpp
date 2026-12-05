#include "hook_expr.hpp"

#include <cctype>

namespace hx {
namespace {

bool ishex(char c) { return std::isxdigit((unsigned char)c) != 0; }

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

} // namespace hx
