// code_editor.cpp — shared ImGui syntax-highlighted code editor with line
// numbers, error-line jump, undo/redo, find/replace, auto-indent, autocomplete,
// hover docs, and optional right-side per-line hint gutter (Areas 2 & 3).
#include "code_editor.hpp"
#include "fonts.hpp"
#include "theme.hpp"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace hx {

namespace {

constexpr size_t kMaxUndoSnapshots = 64;

bool is_ident_char(char c) {
    return std::isalnum((unsigned char)c) || c == '_' || c == '.';
}

bool is_word_char(char c) {
    return std::isalnum((unsigned char)c) || c == '_';
}

std::string to_lower_copy(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = (char)std::tolower((unsigned char)c);
    return out;
}

bool is_asm_directive(const std::string& low) {
    static const char* kDirs[] = {
        "alloc", "label", "define", "assert", "aobscanmodule", "aobscan",
        "registersymbol", "unregistersymbol", "dealloc", "globalalloc", "fullaccess",
        "db", "dw", "dd", "dq", "byte", "word", "dword", "qword", "ptr"
    };
    for (const char* d : kDirs) if (low == d) return true;
    return false;
}

bool is_asm_register(const std::string& low) {
    static const char* kRegs[] = {
        "rax","rbx","rcx","rdx","rsi","rdi","rbp","rsp","rip",
        "r8","r9","r10","r11","r12","r13","r14","r15",
        "eax","ebx","ecx","edx","esi","edi","ebp","esp",
        "r8d","r9d","r10d","r11d","r12d","r13d","r14d","r15d",
        "ax","bx","cx","dx","si","di","bp","sp",
        "r8w","r9w","r10w","r11w","r12w","r13w","r14w","r15w",
        "al","bl","cl","dl","ah","bh","ch","dh","sil","dil","bpl","spl",
        "r8b","r9b","r10b","r11b","r12b","r13b","r14b","r15b",
        "xmm0","xmm1","xmm2","xmm3","xmm4","xmm5","xmm6","xmm7",
        "xmm8","xmm9","xmm10","xmm11","xmm12","xmm13","xmm14","xmm15"
    };
    for (const char* r : kRegs) if (low == r) return true;
    return false;
}

bool is_lua_keyword(const std::string& low) {
    static const char* kKw[] = {
        "and","break","do","else","elseif","end","false","for","function",
        "goto","if","in","local","nil","not","or","repeat","return",
        "then","true","until","while"
    };
    for (const char* k : kKw) if (low == k) return true;
    return false;
}

bool looks_hex_or_number(const std::string& tok) {
    if (tok.empty()) return false;
    if (tok.size() > 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
        for (size_t i = 2; i < tok.size(); ++i)
            if (!std::isxdigit((unsigned char)tok[i])) return false;
        return true;
    }
    if (std::isdigit((unsigned char)tok[0])) {
        for (char c : tok)
            if (!std::isxdigit((unsigned char)c) && c != '.' && c != 'h' && c != 'H') return false;
        return true;
    }
    return false;
}

struct EditorColors {
    ImU32 text;
    ImU32 comment;
    ImU32 keyword;    // brand violet #7D5CFF
    ImU32 regOrApi;   // teal
    ImU32 number;     // amber
    ImU32 labelOrStr; // green
    ImU32 directive;  // bright cyan/white
    ImU32 errBg;
    ImU32 gutterText;
    ImU32 gutterBg;
};

EditorColors editor_colors() {
    const Theme& t = active_theme();
    EditorColors c;
    c.text       = ImGui::GetColorU32(t.text);
    c.comment    = ImGui::GetColorU32(t.synComment);
    c.keyword    = ImGui::GetColorU32(t.synKeyword);
    c.regOrApi   = ImGui::GetColorU32(t.synReg);
    c.number     = ImGui::GetColorU32(t.synNumber);
    c.labelOrStr = ImGui::GetColorU32(t.synLabel);
    c.directive  = ImGui::GetColorU32(t.synDirective);
    c.errBg      = IM_COL32(220, 55, 55, 58);
    c.gutterText = ImGui::GetColorU32(t.textMuted);
    c.gutterBg   = IM_COL32(0, 0, 0, 36);
    return c;
}

void split_lines(const char* text, std::vector<std::string>& lines, std::vector<size_t>& lineStarts) {
    lines.clear();
    lineStarts.clear();
    const char* p = text;
    const char* start = text;
    while (*p) {
        if (*p == '\n') {
            lineStarts.push_back((size_t)(start - text));
            size_t len = (size_t)(p - start);
            if (len > 0 && start[len - 1] == '\r') --len;
            lines.emplace_back(start, len);
            start = p + 1;
        }
        ++p;
    }
    lineStarts.push_back((size_t)(start - text));
    lines.emplace_back(start, (size_t)(p - start));
}

void draw_highlighted_line(ImDrawList* dl, ImFont* font, float fontSize, ImVec2 pos,
                           const std::string& line, CodeLang lang, const EditorColors& col) {
    const size_t n = line.size();
    size_t i = 0;
    float x = pos.x;
    auto emit_seg = [&](size_t from, size_t to, ImU32 color) {
        if (to <= from) return;
        const char* b = line.data() + from;
        const char* e = line.data() + to;
        dl->AddText(font, fontSize, ImVec2(x, pos.y), color, b, e);
        x += font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, b, e).x;
    };

    // Detect if this ASM line is a label definition (e.g. "newmem:")
    bool firstWordSeen = false;
    while (i < n) {
        // Comments
        if (lang == CodeLang::Asm) {
            if ((i + 1 < n && line[i] == '/' && line[i + 1] == '/') || line[i] == ';') {
                emit_seg(i, n, col.comment);
                return;
            }
            if (line[i] == '{') {
                size_t end = line.find('}', i + 1);
                size_t to = (end == std::string::npos) ? n : end + 1;
                emit_seg(i, to, col.comment);
                i = to;
                continue;
            }
        } else {
            if (i + 1 < n && line[i] == '-' && line[i + 1] == '-') {
                emit_seg(i, n, col.comment);
                return;
            }
        }
        // Quoted strings
        if (line[i] == '"' || (lang == CodeLang::Lua && line[i] == '\'')) {
            char q = line[i];
            size_t j = i + 1;
            while (j < n && line[j] != q) {
                if (line[j] == '\\' && j + 1 < n) j += 2;
                else ++j;
            }
            if (j < n) ++j;
            emit_seg(i, j, col.labelOrStr);
            i = j;
            continue;
        }
        // Whitespace
        if (std::isspace((unsigned char)line[i])) {
            size_t j = i + 1;
            while (j < n && std::isspace((unsigned char)line[j])) ++j;
            emit_seg(i, j, col.text);
            i = j;
            continue;
        }
        // Word / number / dotted identifier
        if (is_word_char(line[i])) {
            size_t j = i + 1;
            while (j < n && (lang == CodeLang::Lua ? is_ident_char(line[j]) : is_word_char(line[j]))) ++j;
            std::string tok = line.substr(i, j - i);
            std::string low = to_lower_copy(tok);
            ImU32 color = col.text;
            if (lang == CodeLang::Asm) {
                if (j < n && line[j] == ':' && !firstWordSeen) {
                    ++j;
                    color = col.labelOrStr;
                } else if (is_asm_directive(low)) {
                    color = col.directive;
                } else if (is_asm_register(low)) {
                    color = col.regOrApi;
                } else if (looks_hex_or_number(tok)) {
                    color = col.number;
                } else if (!firstWordSeen) {
                    color = col.keyword;
                }
                firstWordSeen = true;
            } else {
                if (low.rfind("umf.", 0) == 0 || low == "umf") {
                    color = col.regOrApi;
                } else if (is_lua_keyword(low)) {
                    color = col.keyword;
                } else if (looks_hex_or_number(tok)) {
                    color = col.number;
                }
            }
            emit_seg(i, j, color);
            i = j;
            continue;
        }
        // Punctuation
        emit_seg(i, i + 1, col.text);
        ++i;
    }
}

struct InputCbData {
    CodeEditorState* st = nullptr;
    CodeLang lang = CodeLang::Asm;
    bool autoIndented = false;
};

int editor_input_callback(ImGuiInputTextCallbackData* data) {
    auto* ctx = static_cast<InputCbData*>(data->UserData);
    if (!ctx || !ctx->st) return 0;
    CodeEditorState& st = *ctx->st;
    if (st.pendingCursorPos >= 0) {
        int clamped = (std::min)(st.pendingCursorPos, data->BufTextLen);
        data->CursorPos = clamped;
        data->SelectionStart = clamped;
        data->SelectionEnd = clamped;
        st.pendingCursorPos = -1;
    }
    // Auto-indent when Enter was just inserted after a label/block line.
    if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways && data->CursorPos > 0 &&
        data->Buf[data->CursorPos - 1] == '\n' && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
        int lineStart = data->CursorPos - 2;
        while (lineStart > 0 && data->Buf[lineStart - 1] != '\n') --lineStart;
        if (lineStart < 0) lineStart = 0;
        int indent = 0;
        while (lineStart + indent < data->CursorPos - 1 && data->Buf[lineStart + indent] == ' ') ++indent;
        int trimEnd = data->CursorPos - 1;
        while (trimEnd > lineStart && (data->Buf[trimEnd - 1] == ' ' || data->Buf[trimEnd - 1] == '\r')) --trimEnd;
        bool openBlock = false;
        if (ctx->lang == CodeLang::Asm && trimEnd > lineStart && data->Buf[trimEnd - 1] == ':')
            openBlock = true;
        if (ctx->lang == CodeLang::Lua && trimEnd > lineStart) {
            std::string prev(data->Buf + lineStart, (size_t)(trimEnd - lineStart));
            if (prev.find("function") != std::string::npos || prev.find(" then") != std::string::npos ||
                prev.find(" do") != std::string::npos)
                openBlock = true;
        }
        int want = openBlock ? (indent + 2) : indent;
        if (want > 0 && want <= 16 && data->BufTextLen + want + 1 < data->BufSize) {
            std::string spaces((size_t)want, ' ');
            data->InsertChars(data->CursorPos, spaces.c_str());
        }
    }
    st.cursorPos = data->CursorPos;
    return 0;
}

std::string token_before_cursor(const char* buf, int cursorPos, CodeLang lang, int& tokStart) {
    tokStart = cursorPos;
    if (!buf || cursorPos <= 0) return {};
    int len = (int)strlen(buf);
    if (cursorPos > len) cursorPos = len;
    int s = cursorPos;
    while (s > 0 && (lang == CodeLang::Lua ? is_ident_char(buf[s - 1]) : is_word_char(buf[s - 1]))) --s;
    tokStart = s;
    return std::string(buf + s, (size_t)(cursorPos - s));
}

std::string token_at_column(const std::string& line, int col, CodeLang lang) {
    if (col < 0 || col >= (int)line.size()) return {};
    auto ok = [&](char c) { return lang == CodeLang::Lua ? is_ident_char(c) : is_word_char(c); };
    if (!ok(line[(size_t)col])) return {};
    int s = col, e = col;
    while (s > 0 && ok(line[(size_t)(s - 1)])) --s;
    while (e < (int)line.size() && ok(line[(size_t)e])) ++e;
    return line.substr((size_t)s, (size_t)(e - s));
}

} // namespace

void code_editor_push_undo(CodeEditorState& st, const char* buf) {
    if (!buf) return;
    std::string cur(buf);
    if (!st.undoStack.empty() && st.undoStack.back() == cur) return;
    st.undoStack.push_back(std::move(cur));
    if (st.undoStack.size() > kMaxUndoSnapshots) st.undoStack.erase(st.undoStack.begin());
    st.redoStack.clear();
}

bool code_editor_insert(char* buf, size_t cap, CodeEditorState& st, const std::string& snippet) {
    if (!buf || !cap || snippet.empty()) return false;
    std::string cur(buf);
    if (cur.size() + snippet.size() + 1 > cap) return false;
    code_editor_push_undo(st, buf);
    int pos = st.cursorPos;
    if (pos < 0 || pos > (int)cur.size()) pos = (int)cur.size();
    cur.insert((size_t)pos, snippet);
    memcpy(buf, cur.data(), cur.size() + 1);
    st.lastText = cur;
    st.pendingCursorPos = pos + (int)snippet.size();
    st.requestFocus = true;
    return true;
}

bool draw_code_editor(const char* id, char* buf, size_t cap, CodeLang lang,
                      CodeEditorState& st, float height,
                      const CodeEditorCallbacks& cb) {
    bool modified = false;
    if (!st.initialized) {
        st.lastText = buf ? buf : "";
        st.initialized = true;
    }

    ImGui::PushID(id);
    const ImGuiIO& io = ImGui::GetIO();

    // Compute line structure and cursor line/col.
    std::vector<std::string> lines;
    std::vector<size_t> lineStarts;
    split_lines(buf, lines, lineStarts);
    st.cursorLine = 1;
    st.cursorCol = 1;
    for (size_t i = 0; i < lineStarts.size(); ++i) {
        if ((size_t)st.cursorPos >= lineStarts[i]) {
            st.cursorLine = (int)i + 1;
            st.cursorCol = (int)((size_t)st.cursorPos - lineStarts[i]) + 1;
        }
    }

    // Keyboard shortcuts when window is focused.
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
            st.findOpen = true;
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_H, false)) {
            st.findOpen = true;
            st.replaceOpen = true;
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false) && !st.undoStack.empty()) {
            st.redoStack.push_back(buf);
            if (st.redoStack.size() > kMaxUndoSnapshots) st.redoStack.erase(st.redoStack.begin());
            const std::string& prev = st.undoStack.back();
            if (prev.size() < cap) {
                memcpy(buf, prev.data(), prev.size() + 1);
                st.lastText = prev;
                modified = true;
            }
            st.undoStack.pop_back();
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false) && !st.redoStack.empty()) {
            st.undoStack.push_back(buf);
            const std::string& next = st.redoStack.back();
            if (next.size() < cap) {
                memcpy(buf, next.data(), next.size() + 1);
                st.lastText = next;
                modified = true;
            }
            st.redoStack.pop_back();
        }
    }

    // Mini editor toolbar: Find / Replace / Undo / Redo / Ln,Col.
    if (ImGui::SmallButton("Find")) st.findOpen = !st.findOpen;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Find in editor (Ctrl+F)");
    ImGui::SameLine();
    if (ImGui::SmallButton("Replace")) { st.findOpen = true; st.replaceOpen = !st.replaceOpen; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Find and replace (Ctrl+H)");
    ImGui::SameLine();
    const bool undoEmpty = st.undoStack.empty();
    if (undoEmpty) ImGui::BeginDisabled();
    if (ImGui::SmallButton("Undo")) {
        st.redoStack.push_back(buf);
        const std::string& prev = st.undoStack.back();
        if (prev.size() < cap) { memcpy(buf, prev.data(), prev.size() + 1); st.lastText = prev; modified = true; }
        st.undoStack.pop_back();
    }
    if (undoEmpty) ImGui::EndDisabled();
    ImGui::SameLine();
    const bool redoEmpty = st.redoStack.empty();
    if (redoEmpty) ImGui::BeginDisabled();
    if (ImGui::SmallButton("Redo")) {
        st.undoStack.push_back(buf);
        const std::string& next = st.redoStack.back();
        if (next.size() < cap) { memcpy(buf, next.data(), next.size() + 1); st.lastText = next; modified = true; }
        st.redoStack.pop_back();
    }
    if (redoEmpty) ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Ln %d, Col %d (%zu lines)", st.cursorLine, st.cursorCol, lines.size());
    if (st.errorLine > 0) {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
        if (ImGui::SmallButton(("Jump to error (L" + std::to_string(st.errorLine) + ")").c_str()))
            st.jumpToLine = st.errorLine;
        ImGui::PopStyleColor();
    }

    // Find / Replace bar.
    if (st.findOpen) {
        std::string full(buf);
        std::vector<size_t> matches;
        if (st.findBuf[0]) {
            std::string needle = to_lower_copy(st.findBuf);
            std::string hay = to_lower_copy(full);
            size_t p = 0;
            while ((p = hay.find(needle, p)) != std::string::npos) {
                matches.push_back(p);
                p += needle.size();
            }
        }
        ImGui::SetNextItemWidth(160);
        ImGui::InputTextWithHint("##find", "find...", st.findBuf, sizeof(st.findBuf));
        ImGui::SameLine();
        ImGui::TextDisabled("%zu match%s", matches.size(), matches.size() == 1 ? "" : "es");
        ImGui::SameLine();
        if (matches.empty()) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Prev")) {
            st.findMatchIndex = (st.findMatchIndex <= 0) ? (int)matches.size() - 1 : st.findMatchIndex - 1;
            size_t pos = matches[(size_t)st.findMatchIndex];
            st.pendingCursorPos = (int)pos;
            for (size_t li = 0; li < lineStarts.size(); ++li)
                if (pos >= lineStarts[li]) st.jumpToLine = (int)li + 1;
            st.requestFocus = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Next")) {
            st.findMatchIndex = (st.findMatchIndex + 1) % (int)matches.size();
            size_t pos = matches[(size_t)st.findMatchIndex];
            st.pendingCursorPos = (int)pos;
            for (size_t li = 0; li < lineStarts.size(); ++li)
                if (pos >= lineStarts[li]) st.jumpToLine = (int)li + 1;
            st.requestFocus = true;
        }
        if (matches.empty()) ImGui::EndDisabled();
        if (st.replaceOpen) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(140);
            ImGui::InputTextWithHint("##repl", "replace with...", st.replaceBuf, sizeof(st.replaceBuf));
            ImGui::SameLine();
            if (matches.empty()) ImGui::BeginDisabled();
            if (ImGui::SmallButton("Replace")) {
                int idx = st.findMatchIndex % (int)matches.size();
                size_t pos = matches[(size_t)idx];
                size_t flen = strlen(st.findBuf);
                std::string rep(st.replaceBuf);
                if (full.size() - flen + rep.size() + 1 <= cap) {
                    code_editor_push_undo(st, buf);
                    full.replace(pos, flen, rep);
                    memcpy(buf, full.data(), full.size() + 1);
                    st.lastText = full;
                    modified = true;
                }
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Replace all")) st.confirmReplaceAll = true;
            if (matches.empty()) ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x##closefind")) { st.findOpen = false; st.replaceOpen = false; }

        if (st.confirmReplaceAll) {
            ImGui::OpenPopup("Confirm replace all");
            st.confirmReplaceAll = false;
        }
        if (ImGui::BeginPopupModal("Confirm replace all", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Replace all %zu occurrence(s) of '%s' with '%s'?",
                        matches.size(), st.findBuf, st.replaceBuf);
            if (ImGui::Button("Replace all", ImVec2(110, 0))) {
                size_t flen = strlen(st.findBuf);
                std::string rep(st.replaceBuf);
                if (flen > 0) {
                    code_editor_push_undo(st, buf);
                    std::string out;
                    out.reserve(full.size());
                    size_t last = 0;
                    for (size_t pos : matches) {
                        out.append(full, last, pos - last);
                        out += rep;
                        last = pos + flen;
                    }
                    out.append(full, last, full.size() - last);
                    if (out.size() + 1 <= cap) {
                        memcpy(buf, out.data(), out.size() + 1);
                        st.lastText = out;
                        modified = true;
                    }
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

    // Main scrollable code surface: outer BeginChild handles vertical scroll so
    // the InputTextMultiline never scrolls internally and syntax tokens align
    // to 0.00px with the caret and selection!
    hx::push_code_font();
    const float lineH = ImGui::GetTextLineHeight();
    const float fontSize = ImGui::GetFontSize();
    ImFont* font = ImGui::GetFont();
    const float charW = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, "M").x;
    const float padY = ImGui::GetStyle().FramePadding.y;
    const float padX = ImGui::GetStyle().FramePadding.x;
    const float gutterW = 42.0f;
    const float hintW = cb.lineHint ? 66.0f : 0.0f;
    const float contentH = (std::max)(height - 16.0f, (float)(lines.size() + 2) * lineH + padY * 2.0f);
    const EditorColors col = editor_colors();

    ImGui::BeginChild("##edscroll", ImVec2(-1, height), true, ImGuiWindowFlags_HorizontalScrollbar);
    if (st.jumpToLine > 0) {
        const float targetY = (std::max)(0.0f, (float)(st.jumpToLine - 1) * lineH - lineH * 2.0f);
        ImGui::SetScrollY(targetY);
        if ((size_t)(st.jumpToLine - 1) < lineStarts.size())
            st.pendingCursorPos = (int)lineStarts[(size_t)(st.jumpToLine - 1)];
        st.jumpToLine = 0;
    }

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float availW = ImGui::GetContentRegionAvail().x;
    const float codeW = (std::max)(260.0f, availW - gutterW - hintW - 8.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Draw gutter background + line numbers + error-line highlight.
    dl->AddRectFilled(origin, ImVec2(origin.x + gutterW, origin.y + contentH), col.gutterBg);
    for (size_t li = 0; li < lines.size(); ++li) {
        const float y = origin.y + padY + (float)li * lineH;
        if ((int)li + 1 == st.errorLine) {
            dl->AddRectFilled(ImVec2(origin.x, y), ImVec2(origin.x + gutterW + codeW + hintW, y + lineH), col.errBg);
        }
        char num[16];
        snprintf(num, sizeof(num), "%3zu", li + 1);
        dl->AddText(font, fontSize, ImVec2(origin.x + 4.0f, y),
                    ((int)li + 1 == st.errorLine) ? IM_COL32(255, 110, 110, 255) : col.gutterText, num);
    }

    // Place transparent-text InputTextMultiline at (origin.x + gutterW + 2, origin.y).
    ImGui::SetCursorScreenPos(ImVec2(origin.x + gutterW + 2.0f, origin.y));
    if (st.requestFocus) {
        ImGui::SetKeyboardFocusHere();
        st.requestFocus = false;
    }
    InputCbData cbData{&st, lang, false};
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    if (ImGui::InputTextMultiline("##input", buf, cap, ImVec2(codeW, contentH),
                                  ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CallbackAlways,
                                  editor_input_callback, &cbData)) {
        modified = true;
    }
    ImGui::PopStyleColor(2);
    const bool editorHovered = ImGui::IsItemHovered();

    // Draw syntax-highlighted tokens over the exact InputTextMultiline text origin.
    const ImVec2 textOrigin(origin.x + gutterW + 2.0f + padX, origin.y + padY);
    if (cb.lineHint) {
        if (st.cachedHintLines.size() != lines.size()) {
            st.cachedHintLines.resize(lines.size());
            st.cachedHints.resize(lines.size());
        }
    }
    for (size_t li = 0; li < lines.size(); ++li) {
        const float y = textOrigin.y + (float)li * lineH;
        draw_highlighted_line(dl, font, fontSize, ImVec2(textOrigin.x, y), lines[li], lang, col);
        if (cb.lineHint && !lines[li].empty()) {
            if (st.cachedHintLines[li] != lines[li]) {
                st.cachedHintLines[li] = lines[li];
                st.cachedHints[li] = cb.lineHint(lines[li]);
            }
            if (!st.cachedHints[li].empty()) {
                dl->AddText(font, fontSize, ImVec2(origin.x + gutterW + codeW + 8.0f, y),
                            col.gutterText, st.cachedHints[li].c_str());
            }
        }
    }

    // Hover documentation tooltip for token under mouse.
    if (editorHovered && cb.hoverDoc && charW > 0.0f && lineH > 0.0f) {
        const ImVec2 m = io.MousePos;
        const int hLine = (int)((m.y - textOrigin.y) / lineH);
        const int hCol  = (int)((m.x - textOrigin.x) / charW);
        if (hLine >= 0 && hLine < (int)lines.size()) {
            const std::string tok = token_at_column(lines[(size_t)hLine], hCol, lang);
            if (!tok.empty()) {
                const std::string doc = cb.hoverDoc(tok);
                if (!doc.empty()) {
                    hx::pop_code_font();
                    ImGui::SetTooltip("%s: %s", tok.c_str(), doc.c_str());
                    hx::push_code_font();
                }
            }
        }
    }

    ImGui::EndChild();
    hx::pop_code_font();

    // Track undo history when buffer changed.
    if (modified) {
        std::string now(buf);
        if (now != st.lastText) {
            code_editor_push_undo(st, st.lastText.c_str());
            st.lastText = std::move(now);
        }
    }

    // Autocomplete strip below editor when typing 2+ chars (or "umf.").
    if (cb.completions) {
        int tokStart = 0;
        const std::string prefix = token_before_cursor(buf, st.cursorPos, lang, tokStart);
        const bool trigger = prefix.size() >= 2 || (lang == CodeLang::Lua && prefix.rfind("umf.", 0) == 0);
        if (trigger) {
            auto cands = cb.completions(prefix, std::string(buf));
            if (!cands.empty()) {
                ImGui::TextDisabled("Complete:");
                const size_t shown = (std::min)(cands.size(), (size_t)8);
                for (size_t ci = 0; ci < shown; ++ci) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton((cands[ci] + "##ac" + std::to_string(ci)).c_str())) {
                        std::string cur(buf);
                        if (cur.size() - prefix.size() + cands[ci].size() + 1 <= cap) {
                            code_editor_push_undo(st, buf);
                            cur.replace((size_t)tokStart, prefix.size(), cands[ci]);
                            memcpy(buf, cur.data(), cur.size() + 1);
                            st.lastText = cur;
                            st.pendingCursorPos = tokStart + (int)cands[ci].size();
                            st.requestFocus = true;
                            modified = true;
                        }
                    }
                }
            }
        }
    }

    ImGui::PopID();
    return modified;
}

} // namespace hx
