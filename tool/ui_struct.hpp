// ui_struct.hpp — struct-dissector model, limits, and helpers (extracted from app.cpp).
//
// The type table, StructLayoutText, and the struct_* helpers used by the tab and
// by the headless selftest live here. FieldTypeDef/kFieldTypes are inline
// constexpr so every translation unit sees one definition.
#pragma once

#include "app_state.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// ── struct dissector model ───────────────────────────────────────────────────
struct FieldTypeDef { const char* name; int size; };
inline constexpr FieldTypeDef kFieldTypes[] = {
    { "int32",   4 }, { "uint32", 4 }, { "float",  4 },
    { "int64",   8 }, { "double", 8 }, { "pointer", 8 },
    { "int16",   2 }, { "uint16", 2 },
    { "int8",    1 }, { "uint8",  1 }, { "bool",   1 },
    { "vec3",   12 }, { "string", 32 }, { "hex64",  8 },
};
inline constexpr int kFieldTypeCount = (int)(sizeof(kFieldTypes) / sizeof(kFieldTypes[0]));

struct StructLayoutText {
    std::vector<StructField> fields;
    std::string className;
};

// Shared text/row limits (Struct layout + pointer-map parsers both use these).
inline constexpr size_t kMaxMapRowBytes = 8192;
inline constexpr size_t kMaxStructText = 8u << 20;
inline constexpr size_t kMaxStructFields = 16384;
inline constexpr size_t kMaxStructClassBytes = 4096;

// ── type-table helpers ───────────────────────────────────────────────────────
int  field_type_by_name(std::string_view n);
bool valid_field_type(int type);
bool struct_field_span(uintptr_t base, int offset, int type, uintptr_t& address);
bool struct_trainer_type(int type, int& out, std::string* error = nullptr);
void cancel_struct_edit(App& app);

// ── layout / edit helpers ────────────────────────────────────────────────────
bool struct_edit_context_valid(const App& app, uintptr_t base);
void clear_struct_layout(App& app);
bool struct_add_field(App& app);
bool struct_remove_field(App& app, size_t index);
std::string rtti_class_name(App& app, uintptr_t base);
void struct_analyze(App& app, uintptr_t base);
bool read_struct_field(const App& app, uintptr_t base, int offset, int type,
                       uint8_t (&out)[32], std::string* error = nullptr);
std::string format_struct_bytes(App& app, const uint8_t* b, int type, bool editable);
std::string struct_field_text(App& app, uintptr_t base, int offset, int type, bool editable = false);
bool parse_struct_value(int type, std::string_view text, uint8_t (&out)[32], std::string* error = nullptr);
bool struct_write_field(App& app, uintptr_t base, int offset, int type, std::string_view text,
                        std::string* error = nullptr);
bool begin_struct_edit(App& app, size_t index, uintptr_t base);
bool commit_struct_edit(App& app, uintptr_t base);
bool follow_struct_field(App& app, uintptr_t base, size_t index);
bool parse_struct_layout_text(std::string_view text, StructLayoutText& out, std::string* error = nullptr);
bool serialize_struct_layout_text(const std::vector<StructField>& fields, std::string_view className,
                                  std::string& out, std::string* error = nullptr);
bool load_struct_layout_text(App& app, std::string_view text, std::string* error = nullptr);
bool save_struct_layout(App& app, const std::string& path);
bool load_struct_layout(App& app, const std::string& path);
void struct_export_cpp(App& app);
