#include "lua_text.hpp"

#include <cctype>
#include <cstring>

namespace hx {

namespace {

bool ident_start(char c) { return std::isalpha((unsigned char)c) || c == '_'; }
bool ident_char(char c) { return std::isalnum((unsigned char)c) || c == '_'; }

void push(std::vector<LuaSpan>& out, size_t begin, size_t end, LuaToken kind) {
    if (end > begin) out.push_back({begin, end - begin, kind});
}

// Skip a long bracket [[ ... ]] / [==[ ... ]==] starting at `i`.
// Returns the index just past the closing bracket, or source.size() if unterminated.
size_t long_bracket_end(std::string_view s, size_t i, bool& wasLong) {
    wasLong = false;
    if (i >= s.size() || s[i] != '[') return i;
    size_t j = i + 1;
    size_t level = 0;
    while (j < s.size() && s[j] == '=') { ++level; ++j; }
    if (j >= s.size() || s[j] != '[') return i;   // not a long bracket
    wasLong = true;
    j += 1;
    for (; j < s.size(); ++j) {
        if (s[j] == ']') {
            size_t k = j + 1, closeLevel = 0;
            while (k < s.size() && s[k] == '=') { ++closeLevel; ++k; }
            if (closeLevel == level && k < s.size() && s[k] == ']') return k + 1;
        }
    }
    return s.size();
}

} // namespace

bool lua_is_keyword(std::string_view w) noexcept {
    static const char* kKeywords[] = {
        "and", "break", "do", "else", "elseif", "end", "false", "for", "function",
        "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then",
        "true", "until", "while",
    };
    for (const char* k : kKeywords)
        if (w == k) return true;
    return false;
}

std::vector<LuaSpan> tokenize_lua(std::string_view s) {
    std::vector<LuaSpan> out;
    out.reserve(s.size() / 4 + 8);
    size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];

        // Line comment: -- not followed by [[ long bracket.
        if (c == '-' && i + 1 < s.size() && s[i + 1] == '-') {
            bool wasLong = false;
            size_t longEnd = long_bracket_end(s, i + 2, wasLong);
            if (wasLong) { push(out, i, longEnd, LuaToken::Comment); i = longEnd; continue; }
            size_t end = s.find('\n', i);
            if (end == std::string_view::npos) end = s.size();
            push(out, i, end, LuaToken::Comment);
            i = end;
            continue;
        }

        // Long string.
        if (c == '[') {
            bool wasLong = false;
            size_t longEnd = long_bracket_end(s, i, wasLong);
            if (wasLong) { push(out, i, longEnd, LuaToken::String); i = longEnd; continue; }
        }

        // Quoted string.
        if (c == '"' || c == '\'') {
            const char quote = c;
            size_t j = i + 1;
            while (j < s.size()) {
                if (s[j] == '\\' && j + 1 < s.size()) { j += 2; continue; }
                if (s[j] == quote) { ++j; break; }
                if (s[j] == '\n') break;   // unterminated: stop at line end
                ++j;
            }
            push(out, i, j, LuaToken::String);
            i = j;
            continue;
        }

        // Number.
        if (std::isdigit((unsigned char)c) || (c == '.' && i + 1 < s.size() && std::isdigit((unsigned char)s[i + 1]))) {
            size_t j = i;
            while (j < s.size() && (std::isalnum((unsigned char)s[j]) || s[j] == '.' ||
                                    s[j] == '_' || s[j] == 'x' || s[j] == 'X' ||
                                    s[j] == 'e' || s[j] == 'E' || s[j] == '+' || s[j] == '-')) {
                // Only allow +/- right after an exponent marker.
                if ((s[j] == '+' || s[j] == '-') &&
                    !(j > i && (s[j - 1] == 'e' || s[j - 1] == 'E' || s[j - 1] == 'p' || s[j - 1] == 'P')))
                    break;
                ++j;
            }
            push(out, i, j, LuaToken::Number);
            i = j;
            continue;
        }

        // Identifier / keyword.
        if (ident_start(c)) {
            size_t j = i + 1;
            while (j < s.size() && ident_char(s[j])) ++j;
            const std::string_view word = s.substr(i, j - i);
            push(out, i, j, lua_is_keyword(word) ? LuaToken::Keyword : LuaToken::Identifier);
            i = j;
            continue;
        }

        // Everything else is plain.
        size_t j = i + 1;
        while (j < s.size() && !ident_start(s[j]) && !std::isdigit((unsigned char)s[j]) &&
               s[j] != '"' && s[j] != '\'' && s[j] != '-' && s[j] != '[')
            ++j;
        push(out, i, j, LuaToken::Plain);
        i = j;
    }
    return out;
}

int lua_error_line(std::string_view error) noexcept {
    // Bare "LINE: message" form: the token before the first ':' is all digits.
    {
        size_t colon = error.find(':');
        if (colon != std::string_view::npos && colon > 0) {
            bool allDigits = true;
            int value = 0;
            for (size_t k = 0; k < colon; ++k) {
                if (!std::isdigit((unsigned char)error[k])) { allDigits = false; break; }
                value = value * 10 + (error[k] - '0');
                if (value > 1000000) { allDigits = false; break; }
            }
            if (allDigits) return value;
        }
    }
    // Accept a line number that appears before the first ':' in a leading
    // "chunk:LINE:" or "[string ...]:LINE:" prefix. Scan the first token region.
    size_t i = 0;
    // Optional "chunk" or "[string ...]" prefix.
    if (!error.empty() && error[0] == '[') {
        size_t close = error.find(']');
        if (close == std::string_view::npos) return 0;
        i = close + 1;
        if (i < error.size() && error[i] == ':') ++i; else return 0;
    } else {
        // "name:..." — skip up to the first colon, but only if the name looks like
        // a chunk name (no spaces before the colon).
        size_t colon = error.find(':');
        if (colon == std::string_view::npos || colon == 0) return 0;
        for (size_t k = 0; k < colon; ++k)
            if (std::isspace((unsigned char)error[k])) return 0;
        i = colon + 1;
    }
    int value = 0;
    size_t digits = 0;
    while (i < error.size() && std::isdigit((unsigned char)error[i])) {
        value = value * 10 + (error[i] - '0');
        if (value > 1000000) return 0;   // implausible line
        ++i; ++digits;
    }
    if (!digits) return 0;
    if (i < error.size() && error[i] == ':') return value;
    return 0;
}

} // namespace hx
