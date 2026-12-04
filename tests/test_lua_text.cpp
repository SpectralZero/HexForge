// Lua editor support: highlighting tokenizer and error-line extraction.
#include "test_trainer.hpp"
#include "../tool/lua_text.hpp"
#include <functional>

#include <cstdio>
#include <string>

void test_lua_text(const std::function<void(bool, const std::string&)>& check) {
    using hx::LuaToken;
    using hx::tokenize_lua;

    // Spans cover the input exactly, with no gaps or overlaps.
    {
        const std::string src =
            "-- a comment\nlocal x = 42\nif x > 1 then print(\"hi\") end\n";
        const auto spans = tokenize_lua(src);
        size_t cursor = 0;
        bool contiguous = true;
        for (const auto& s : spans) {
            if (s.begin != cursor) { contiguous = false; break; }
            cursor = s.begin + s.length;
        }
        check(contiguous && cursor == src.size(),
              "lua_text: token spans cover the source with no gaps or overlaps");
    }
    // Keywords, strings and comments are classified.
    {
        const std::string src = "local s = \"abc\" -- note\n";
        const auto spans = tokenize_lua(src);
        bool sawKeyword = false, sawString = false, sawComment = false;
        for (const auto& s : spans) {
            if (s.kind == LuaToken::Keyword && src.substr(s.begin, s.length) == "local") sawKeyword = true;
            if (s.kind == LuaToken::String) sawString = true;
            if (s.kind == LuaToken::Comment && src.substr(s.begin, 4) == "-- n") sawComment = true;
        }
        check(sawKeyword && sawString && sawComment,
              "lua_text: keyword, string and comment tokens are identified");
    }
    // A long comment and a long string are single tokens.
    {
        const std::string src = "--[[ block\ncomment ]]\nx = [[long\nstring]]\n";
        const auto spans = tokenize_lua(src);
        int comments = 0, strings = 0;
        for (const auto& s : spans) {
            if (s.kind == LuaToken::Comment) ++comments;
            if (s.kind == LuaToken::String) ++strings;
        }
        check(comments == 1 && strings == 1, "lua_text: long comments and long strings are single tokens");
    }
    // An unterminated string still produces a span to end of line, not a crash.
    {
        const std::string src = "x = \"unterminated\n";
        const auto spans = tokenize_lua(src);
        check(!spans.empty(), "lua_text: an unterminated string tokenises without crashing");
    }
    // Error-line extraction across the real Lua message shapes.
    check(hx::lua_error_line("[string \"chunk\"]:12: attempt to index a nil value") == 12,
          "lua_text: parses [string \"...\"]:LINE: errors");
    check(hx::lua_error_line("mychunk:7: boom") == 7, "lua_text: parses chunk:LINE: errors");
    check(hx::lua_error_line("9: bare line") == 9, "lua_text: parses bare LINE: errors");
    check(hx::lua_error_line("attempt to index a nil value") == 0,
          "lua_text: an error with no location yields 0");
    check(hx::lua_error_line("bad name with spaces:12: x") == 0,
          "lua_text: a spaced prefix is not mistaken for a chunk name");
    check(hx::lua_error_line("") == 0, "lua_text: an empty error yields 0");
    // Keyword table.
    check(hx::lua_is_keyword("function") && hx::lua_is_keyword("end") && !hx::lua_is_keyword("print"),
          "lua_text: keyword detection matches Lua's reserved words");
}
