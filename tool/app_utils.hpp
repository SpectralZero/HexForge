// app_utils.hpp — shared helpers extracted from app.cpp.
//
// These are the pure/text utilities and the app-state actions used by more
// than one translation unit. Bodies live in app_utils.cpp (or, for the two
// function templates, right here); nothing about their behavior changed.
#pragma once

#include "app_state.hpp"
#include "imgui.h"        // ImVec4 (accent_color)

#include <cstddef>
#include <cstdint>
#include <cstring>        // memmove (copy_ui_text)
#include <string>
#include <string_view>
#include <vector>

// ── text / conversion ────────────────────────────────────────────────────────
std::wstring     exe_dir();
std::wstring     u2w(const std::string& s);
std::wstring     widen(const std::string& s);
std::string      w2u(const std::wstring& w);
std::string      lower(std::string s);
bool             input_error(std::string* error, const std::string& message);
std::string_view trim_input(std::string_view s);
bool             text_equal_ci(std::string_view a, std::string_view b);
bool             decode_utf8(std::string_view text, std::wstring& out);
bool             process_name_equal(std::string_view a, std::string_view b);
bool             fits_ui_text(std::string_view text, size_t capacity);
bool             ui_buffer_text(const char* buffer, size_t capacity, std::string_view& out);
bool             checked_span(uintptr_t base, size_t offset, size_t extent, uintptr_t& out);
bool             parse_hex_uint(std::string_view text, uint64_t& out);
std::string      json_escape(const std::string& in);
std::string      read_whole_file(const std::wstring& path);
std::string      pick_file(bool save, const wchar_t* filter, const wchar_t* defExt,
                           const wchar_t* initialName = nullptr);

// ── cheat application (defined in app.cpp) ───────────────────────────────────
void apply_freeze(App& app, hx::Cheat& c);
bool trainer_target_matches(const App& app, std::string* error = nullptr);
bool set_cheat_value(App& app, hx::Cheat& c);

// ── templates (must be visible to every caller) ─────────────────────────────
template<size_t N>
bool copy_ui_text(char (&buffer)[N], std::string_view text) {
    if (!fits_ui_text(text, N)) return false;
    if (!text.empty()) memmove(buffer, text.data(), text.size());
    buffer[text.size()] = 0;
    return true;
}

template<class T>
T unpack_value(const uint8_t* bytes) {
    T value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

// Walk complete physical rows, including the final row without a newline.
template<class Row>
bool parse_text_rows(std::string_view text, size_t maxText, size_t maxRows,
                     size_t maxRowBytes, Row&& row, std::string* error) {
    if (text.size() > maxText) return input_error(error, "text exceeds the file budget");
    if (text.find('\0') != std::string_view::npos) return input_error(error, "embedded NUL in text");
    size_t pos = 0, line = 0;
    while (pos < text.size()) {
        if (++line > maxRows) return input_error(error, "too many physical rows");
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view s = text.substr(pos, end - pos);
        pos = end == text.size() ? end : end + 1;
        if (s.size() > maxRowBytes) return input_error(error, "physical row exceeds the byte budget");
        if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
        if (s.find('\r') != std::string_view::npos)
            return input_error(error, "embedded carriage return in a row");
        if (!row(s)) {
            if (error) *error = "line " + std::to_string(line) + ": " + *error;
            return false;
        }
    }
    return true;
}

// ── scan / value editing ─────────────────────────────────────────────────────
hx::ScanType scanTypeOf(int i);
std::string  fmtValueAt(hx::Target& t, uintptr_t addr, hx::ScanType ty);
void         cancel_scalar_edit(App& app);
void         open_scalar_edit(App& app, uintptr_t addr, hx::ScanType type);
bool         writeTyped(App& app, uintptr_t addr, hx::ScanType ty, std::string_view text);
bool         write_scalar_edit(App& app);
bool         write_scalar_batch(const hx::Target& target, const std::vector<uintptr_t>& addresses,
                                hx::ScanType type, std::string_view text, size_t& successes,
                                size_t& failures, std::string* error = nullptr);
void         add_cheat_from(App& app, uintptr_t addr, int type);

// ── theme / patch / disasm / xref / settings ─────────────────────────────────
ImVec4       accent_color(int a);   // legacy index; the brand violet is fixed
void         StyleHexforge(hx::ThemeId theme = hx::ThemeId::Obsidian);

// Shared design-system helpers (consistent hierarchy, button semantics, empty states).
void         ui_section_header(const char* title, const char* subtitle = nullptr);
bool         ui_primary_button(const char* label, const ImVec2& size = ImVec2(0, 0));
bool         ui_danger_button(const char* label, const ImVec2& size = ImVec2(0, 0));
void         ui_empty_state(const char* headline, const char* hint);
void         ui_disabled_tooltip(const char* reason);
std::vector<hx::ActiveScript> code_patch_owners(const App& app);
void         disassemble_at(App& app, uintptr_t a);
hx::XrefBuildStamp module_stamp(const hx::Target& target, const hx::ModuleEntry& m);
void         xref_load(App& app);
void         xref_save(App& app);
void         save_settings(App& app);
std::string  addr_to_module(App& app, uintptr_t a);
