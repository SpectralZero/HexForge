// code_editor.hpp — shared ImGui syntax-highlighted code editor for Auto Asm
// (Area 2) and Lua (Area 3). Pure Dear ImGui + C++17, zero external deps.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace hx {

enum class CodeLang { Asm, Lua };

struct CodeEditorState {
    std::vector<std::string> undoStack;
    std::vector<std::string> redoStack;
    std::string lastText;
    bool initialized = false;

    bool findOpen = false;
    bool replaceOpen = false;
    char findBuf[128] = "";
    char replaceBuf[128] = "";
    int findMatchIndex = 0;
    bool confirmReplaceAll = false;

    int errorLine = 0;          // 1-based line highlighted in red (0 = none)
    int jumpToLine = 0;         // 1-based line to scroll to on next frame
    int cursorPos = 0;          // byte offset in buffer
    int cursorLine = 1;         // 1-based
    int cursorCol = 1;          // 1-based
    int pendingCursorPos = -1;  // set cursor on next callback
    bool requestFocus = false;

    // Per-line hint cache: avoids re-encoding unchanged lines on every keystroke.
    std::vector<std::string> cachedHintLines;
    std::vector<std::string> cachedHints;
};

struct CodeEditorCallbacks {
    // Optional right-gutter hint per line (e.g. "3B" / "5B" assembled byte count).
    std::function<std::string(const std::string& line)> lineHint;
    // Optional hover doc for an identifier/mnemonic/umf.* token under mouse.
    std::function<std::string(const std::string& token)> hoverDoc;
    // Optional autocomplete candidates for the active token prefix.
    std::function<std::vector<std::string>(const std::string& prefix, const std::string& fullText)> completions;
};

// Draw the syntax-highlighted editor bound to `buf` (capacity `cap`).
// Returns true if the text buffer was modified on this frame.
bool draw_code_editor(const char* id, char* buf, size_t cap, CodeLang lang,
                      CodeEditorState& st, float height,
                      const CodeEditorCallbacks& cb = {});

// Insert `snippet` at the editor's current cursor position (or append if out of bounds)
// and record an undo snapshot.
bool code_editor_insert(char* buf, size_t cap, CodeEditorState& st, const std::string& snippet);

// Record current buffer text into undo history before an external replacement.
void code_editor_push_undo(CodeEditorState& st, const char* buf);

} // namespace hx
