#pragma once

// Lua editor support: tokenising for highlighting, and extracting the line number
// from a Lua runtime error so the editor can jump to it.
//
// Pure: no ImGui, no Lua. Unit tested, so the highlighting can never "sort of"
// work and the error parser cannot depend on a live runtime.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace hx {

enum class LuaToken {
    Plain,
    Keyword,
    String,
    Comment,
    Number,
    Identifier,
};

struct LuaSpan {
    size_t begin = 0;   // byte offset into the source
    size_t length = 0;
    LuaToken kind = LuaToken::Plain;
};

// Tokenise `source`. Spans cover the whole input with no gaps or overlaps; bytes
// that are not specially coloured are Plain. Long strings/comments and nested
// block comments are handled. Unterminated constructs run to end of input, which
// is what a live editor shows while typing.
std::vector<LuaSpan> tokenize_lua(std::string_view source);

// Extract the line number from a Lua error string of the form
//   [string "chunk"]:12: message
//   chunk:12: message
//   12: message
// Returns 0 when no line can be found. Only a leading line reference is accepted,
// so a number inside the message text is not mistaken for a location.
int lua_error_line(std::string_view error) noexcept;

// True when Lua considers `word` a reserved keyword (5.4).
bool lua_is_keyword(std::string_view word) noexcept;

} // namespace hx
