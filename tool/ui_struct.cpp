// ui_struct.cpp — Struct Dissector: helpers and tab (moved verbatim out of app.cpp).
#include "ui_struct.hpp"
#include "region_timeline.hpp"
#include "entity_split.hpp"
#include "app_utils.hpp"
#include "struct_codegen.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <vector>

int field_type_by_name(std::string_view n) {
    for (int i = 0; i < kFieldTypeCount; ++i)
        if (text_equal_ci(kFieldTypes[i].name, n)) return i;
    return -1;
}

bool valid_field_type(int type) { return type >= 0 && type < kFieldTypeCount; }

bool struct_field_span(uintptr_t base, int offset, int type, uintptr_t& address) {
    return valid_field_type(type) && offset >= 0 &&
           checked_span(base, (size_t)offset, (size_t)kFieldTypes[type].size, address);
}

// Only these six interpretations have an exact representation in TrainerDoc.
bool struct_trainer_type(int type, int& out, std::string* error) {
    if (!valid_field_type(type)) return input_error(error, "invalid Struct field type");
    for (int i = 0; i < 6; ++i) {
        if (!strcmp(kFieldTypes[type].name, hx::scan_type_name(i))) { out = i; return true; }
    }
    return input_error(error, std::string("Trainer does not support the exact Struct type ") +
                              kFieldTypes[type].name);
}

void cancel_struct_edit(App& app) {
    app.structEdit = -1;
    app.structEditBase = app.structEditAddr = 0;
    app.structEditOffset = 0;
    app.structEditType = -1;
    app.structEditPid = 0;
    app.structEditBuf[0] = 0;
}

bool struct_edit_context_valid(const App& app, uintptr_t base) {
    if (app.structEdit < 0 || (size_t)app.structEdit >= app.structFields.size() ||
        !app.target.attached() || app.structEditPid != app.target.pid() || base != app.structEditBase) return false;
    const auto& field = app.structFields[(size_t)app.structEdit];
    uintptr_t address = 0;
    return field.type == app.structEditType && field.offset == app.structEditOffset &&
           struct_field_span(base, field.offset, field.type, address) && address == app.structEditAddr;
}

void clear_struct_layout(App& app) {
    cancel_struct_edit(app);
    app.structFields.clear();
    app.structClass.clear();
    app.structStatus.clear();
}

bool struct_add_field(App& app) {
    if (app.structFields.size() >= kMaxStructFields) {
        app.addlog("Struct add field failed: the 16384-field budget is full");
        return false;
    }
    StructField field;
    if (!app.structFields.empty()) {
        const auto& last = app.structFields.back();
        if (!valid_field_type(last.type) || last.offset < 0 || last.offset > INT_MAX - kFieldTypes[last.type].size) {
            app.addlog("Struct add field failed: invalid type or signed offset overflow");
            return false;
        }
        field.offset = last.offset + kFieldTypes[last.type].size;
    }
    try { app.structFields.push_back(field); }
    catch (const std::bad_alloc&) { app.addlog("Struct add field failed: not enough memory"); return false; }
    cancel_struct_edit(app);
    return true;
}

bool struct_remove_field(App& app, size_t index) {
    if (index >= app.structFields.size()) return false;
    cancel_struct_edit(app);
    app.structFields.erase(app.structFields.begin() + index);
    return true;
}

// Read an MSVC RTTI class name for a polymorphic object at `base`.
//   [base]      -> vtable
//   [vtable-8]  -> CompleteObjectLocator (COL)
//   [COL+12]    -> image-relative pointer to a TypeDescriptor
//   [TD+16]     -> mangled name, e.g. ".?AVPlayer@@"
// The image base is the module that contains the COL. Returns "" when the
// object isn't polymorphic or anything looks wrong - this is best-effort.
std::string rtti_class_name(App& app, uintptr_t base) {
    uintptr_t address = 0;
    if (!checked_span(base, 0, 8, address)) return "";
    uintptr_t vt = 0;
    if (!app.target.read(address, &vt, 8) || vt < 0x10000) return "";
    uintptr_t col = 0;
    if (!checked_span(vt - 8, 0, 8, address) || !app.target.read(address, &col, 8) || col < 0x10000) return "";

    uintptr_t modBase = 0;
    for (const auto& m : app.modules)
        if (col >= m.base && col - m.base < m.size) { modBase = m.base; break; }
    if (!modBase) return "";

    uint32_t tdRel = 0;
    if (!checked_span(col, 12, 4, address) || !app.target.read(address, &tdRel, 4) || !tdRel) return "";
    char raw[160] = {};
    uintptr_t descriptor = 0;
    if (!checked_span(modBase, tdRel, 16, descriptor) ||
        !checked_span(descriptor, 16, sizeof(raw) - 1, address) ||
        !app.target.read(address, raw, sizeof(raw) - 1)) return "";
    raw[sizeof(raw) - 1] = 0;

    std::string s = raw;
    if (s.rfind(".?AV", 0) == 0 || s.rfind(".?AU", 0) == 0) s = s.substr(4);
    else if (!s.empty() && s[0] == '.') s = s.substr(1);
    size_t at = s.find("@@");
    if (at != std::string::npos) s = s.substr(0, at);
    if (s.empty() || s.size() > 100) return "";

    // MSVC stores nested names inner-first: "Inner@Outer" is Outer::Inner.
    std::vector<std::string> parts;
    size_t st = 0;
    while (st <= s.size()) {
        size_t a = s.find('@', st);
        parts.push_back(s.substr(st, a == std::string::npos ? std::string::npos : a - st));
        if (a == std::string::npos) break;
        st = a + 1;
    }
    std::string out;
    for (size_t i = parts.size(); i-- > 0;) {
        if (parts[i].empty()) continue;
        if (!out.empty()) out += "::";
        out += parts[i];
    }
    for (char c : out)
        if (!(isalnum((unsigned char)c) || c == '_' || c == ':')) return "";
    return out;
}

// Guess a field layout by looking at the memory. Pointers and plausible floats
// are recognised; everything else falls back to integers. It is a starting
// point you then rename - exactly how a struct layout is built in practice.
void struct_analyze(App& app, uintptr_t base) {
    clear_struct_layout(app);
    if (!base || !app.target.attached()) return;

    app.structClass = rtti_class_name(app, base);
    if (!app.structClass.empty())
        snprintf(app.structNameBuf, sizeof(app.structNameBuf), "%s", app.structClass.c_str());
    else if (!app.structNameBuf[0])
        snprintf(app.structNameBuf, sizeof(app.structNameBuf), "Struct_%llX", (unsigned long long)base);

    auto sane_float = [](float v) {
        if (v != v) return false;                      // NaN
        float a = fabsf(v);
        return a > 1e-4f && a < 1e9f;
    };

    int produced = 0;
    for (int r = 0; r < app.structRows && produced < 512; ++r) {
        int off = r * 8;
        uint8_t b[8] = {};
        uintptr_t address = 0;
        if (!checked_span(base, (size_t)off, 8, address) || !app.target.read(address, b, 8)) break;

        uintptr_t q = 0;
        memcpy(&q, b, 8);
        bool looks_ptr = false;
        if (q >= 0x10000 && q < 0x00007FFFFFFFFFFFULL) {
            uint8_t probe = 0;
            looks_ptr = checked_span(q, 0, 1, address) && app.target.read(address, &probe, 1);
        }

        StructField f;
        f.offset = off;
        if (looks_ptr) {
            f.type = field_type_by_name("pointer");
            // a vtable pointer at +0 is worth labelling
            if (off == 0 && !app.structClass.empty())
                snprintf(f.name, sizeof(f.name), "vtable");
            app.structFields.push_back(f);
            produced++;
            continue;
        }
        // split the qword into two 4-byte fields; float when it looks like one
        for (int half = 0; half < 2; ++half) {
            float fv = 0.0f;
            int32_t iv = 0;
            memcpy(&fv, b + half * 4, 4);
            memcpy(&iv, b + half * 4, 4);
            StructField h;
            h.offset = off + half * 4;
            h.type = field_type_by_name(sane_float(fv) && (iv > 0x100000 || iv < -0x100000)
                                            ? "float" : "int32");
            app.structFields.push_back(h);
            produced++;
        }
    }
    char st[160];
    snprintf(st, sizeof(st), "%zu fields%s", app.structFields.size(),
             app.structClass.empty() ? "" : ("  class: " + app.structClass).c_str());
    app.structStatus = st;
}

bool read_struct_field(const App& app, uintptr_t base, int offset, int type,
                              uint8_t (&out)[32], std::string* error) {
    uintptr_t address = 0;
    if (!struct_field_span(base, offset, type, address))
        return input_error(error, "invalid Struct type, offset, or address span");
    uint8_t staged[32] = {};
    if (!app.target.read(address, staged, (size_t)kFieldTypes[type].size))
        return input_error(error, "could not read the complete Struct field");
    memcpy(out, staged, sizeof(staged));
    return true;
}

std::string format_struct_bytes(App& app, const uint8_t* b, int type, bool editable) {
    if (!valid_field_type(type)) return "??";
    char out[128] = {};
    const char* tn = kFieldTypes[type].name;
    if (!strcmp(tn, "int32"))   snprintf(out, sizeof(out), "%d", unpack_value<int32_t>(b));
    else if (!strcmp(tn, "uint32")) snprintf(out, sizeof(out), "%u", unpack_value<uint32_t>(b));
    else if (!strcmp(tn, "float"))  snprintf(out, sizeof(out), editable ? "%.9g" : "%.4f", unpack_value<float>(b));
    else if (!strcmp(tn, "int64"))  snprintf(out, sizeof(out), "%lld", (long long)unpack_value<int64_t>(b));
    else if (!strcmp(tn, "double")) snprintf(out, sizeof(out), editable ? "%.17g" : "%.6f", unpack_value<double>(b));
    else if (!strcmp(tn, "int16"))  snprintf(out, sizeof(out), "%d", unpack_value<int16_t>(b));
    else if (!strcmp(tn, "uint16")) snprintf(out, sizeof(out), "%u", (unsigned)unpack_value<uint16_t>(b));
    else if (!strcmp(tn, "int8"))   snprintf(out, sizeof(out), "%d", unpack_value<int8_t>(b));
    else if (!strcmp(tn, "uint8"))  snprintf(out, sizeof(out), "%u", (unsigned)b[0]);
    else if (!strcmp(tn, "bool"))   snprintf(out, sizeof(out), "%s", b[0] ? "true" : "false");
    else if (!strcmp(tn, "vec3"))   snprintf(out, sizeof(out), editable ? "%.9g, %.9g, %.9g" : "%.3f, %.3f, %.3f",
                                             unpack_value<float>(b), unpack_value<float>(b + 4), unpack_value<float>(b + 8));
    else if (!strcmp(tn, "string")) {
        size_t length = 0;
        while (length < 32 && b[length]) ++length;
        bool printable = true;
        for (size_t i = 0; i < 16 && i < length; ++i)
            if (b[i] < 0x20 || b[i] > 0x7E) { printable = false; break; }
        return editable || printable ? std::string((const char*)b, length) : "(not text)";
    } else if (!strcmp(tn, "pointer")) {
        uint64_t p = unpack_value<uint64_t>(b);
        std::string mod = !editable && p <= UINTPTR_MAX ? addr_to_module(app, (uintptr_t)p) : "";
        if (!mod.empty()) snprintf(out, sizeof(out), "%016llX -> %s", (unsigned long long)p, mod.c_str());
        else snprintf(out, sizeof(out), "%016llX", (unsigned long long)p);
    } else if (!strcmp(tn, "hex64")) {
        snprintf(out, sizeof(out), "%016llX", (unsigned long long)unpack_value<uint64_t>(b));
    } else {
        return "??";
    }
    return out;
}

std::string struct_field_text(App& app, uintptr_t base, int offset, int type, bool editable) {
    uint8_t bytes[32] = {};
    if (!read_struct_field(app, base, offset, type, bytes)) return "??";
    return format_struct_bytes(app, bytes, type, editable);
}

bool parse_struct_value(int type, std::string_view text, uint8_t (&out)[32], std::string* error) {
    if (!valid_field_type(type)) return input_error(error, "invalid Struct field type");
    if (text.find('\0') != std::string_view::npos) return input_error(error, "embedded NUL in a Struct value");
    uint8_t staged[32] = {};
    const char* tn = kFieldTypes[type].name;
    int sharedType = -1;
    if (struct_trainer_type(type, sharedType)) {
        if (!hx::parse_typed_value(scanTypeOf(sharedType), text, staged, error)) return false;
    } else if (!strcmp(tn, "string")) {
        if (text.size() > 31) return input_error(error, "string fields allow at most 31 payload bytes");
        if (!text.empty()) memcpy(staged, text.data(), text.size());
    } else if (!strcmp(tn, "bool")) {
        text = trim_input(text);
        if (text_equal_ci(text, "true") || text == "1") staged[0] = 1;
        else if (!text_equal_ci(text, "false") && text != "0")
            return input_error(error, "bool must be true, false, 0, or 1");
    } else if (!strcmp(tn, "vec3")) {
        size_t start = 0;
        for (int i = 0; i < 3; ++i) {
            size_t comma = text.find(',', start);
            if ((i < 2 && comma == std::string_view::npos) || (i == 2 && comma != std::string_view::npos))
                return input_error(error, "vec3 requires exactly three comma-separated finite floats");
            std::string_view token = text.substr(start, comma == std::string_view::npos ? comma : comma - start);
            if (!hx::parse_typed_value(hx::ScanType::F32, token, staged + i * 4, error)) return false;
            if (!std::isfinite(unpack_value<float>(staged + i * 4))) return input_error(error, "vec3 components must be finite");
            if (i < 2) start = comma + 1;
        }
    } else if (!strcmp(tn, "pointer") || !strcmp(tn, "hex64")) {
        uint64_t value = 0;
        if (!parse_hex_uint(text, value)) return input_error(error, "pointer/hex64 requires complete unsigned hexadecimal");
        memcpy(staged, &value, sizeof(value));
    } else if (!strcmp(tn, "uint8") || !strcmp(tn, "uint16") || !strcmp(tn, "uint32")) {
        text = trim_input(text);
        uint64_t value = 0;
        int base = text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X') ? 16 : 10;
        uint64_t maximum = !strcmp(tn, "uint8") ? UINT8_MAX : !strcmp(tn, "uint16") ? UINT16_MAX : UINT32_MAX;
        if (text.empty() || text.front() == '-' || text.front() == '+' ||
            !hx::parse_uint64(text, base, value) || value > maximum)
            return input_error(error, "unsigned Struct value is invalid or out of range");
        if (!strcmp(tn, "uint8")) { uint8_t v = (uint8_t)value; memcpy(staged, &v, sizeof(v)); }
        else if (!strcmp(tn, "uint16")) { uint16_t v = (uint16_t)value; memcpy(staged, &v, sizeof(v)); }
        else { uint32_t v = (uint32_t)value; memcpy(staged, &v, sizeof(v)); }
    } else return input_error(error, "unsupported Struct value type");
    memcpy(out, staged, sizeof(staged));
    return true;
}

bool struct_write_field(App& app, uintptr_t base, int offset, int type, std::string_view text,
                                std::string* error) {
    uintptr_t address = 0;
    if (!struct_field_span(base, offset, type, address))
        return input_error(error, "invalid Struct type, offset, or address span");
    uint8_t bytes[32] = {};
    if (!parse_struct_value(type, text, bytes, error)) return false;
    if (!app.target.write(address, bytes, (size_t)kFieldTypes[type].size))
        return input_error(error, "could not write the complete Struct field");
    return true;
}

bool begin_struct_edit(App& app, size_t index, uintptr_t base) {
    std::string error;
    if (index >= app.structFields.size() || index > INT_MAX) {
        app.addlog("Struct edit failed: stale field index");
        return false;
    }
    const auto& field = app.structFields[index];
    uint8_t bytes[32] = {};
    uintptr_t address = 0;
    if (!struct_field_span(base, field.offset, field.type, address) ||
        !read_struct_field(app, base, field.offset, field.type, bytes, &error)) {
        app.addlog("Struct edit failed: " + (error.empty() ? "invalid field span" : error));
        return false;
    }
    std::string text = format_struct_bytes(app, bytes, field.type, true);
    if (!copy_ui_text(app.structEditBuf, text)) {
        app.addlog("Struct edit failed: the complete editable value does not fit");
        return false;
    }
    app.structEdit = (int)index;
    app.structEditBase = base;
    app.structEditAddr = address;
    app.structEditOffset = field.offset;
    app.structEditType = field.type;
    app.structEditPid = app.target.pid();
    return true;
}

bool commit_struct_edit(App& app, uintptr_t base) {
    if (!struct_edit_context_valid(app, base)) {
        app.addlog("Struct write failed: stale field, type, base, or target context");
        cancel_struct_edit(app);
        return false;
    }
    std::string error;
    if (!struct_write_field(app, app.structEditBase, app.structEditOffset, app.structEditType, app.structEditBuf, &error)) {
        app.addlog("Struct write failed: " + error);
        app.toast("Struct write failed - see Log");
        return false;
    }
    std::string_view name;
    const auto& field = app.structFields[(size_t)app.structEdit];
    if (!ui_buffer_text(field.name, sizeof(field.name), name) || name.empty()) name = "field";
    app.addlog("struct write " + std::string(name) + " = " + app.structEditBuf);
    cancel_struct_edit(app);
    return true;
}

bool follow_struct_field(App& app, uintptr_t base, size_t index) {
    if (index >= app.structFields.size()) { app.addlog("Struct follow failed: stale field index"); return false; }
    const auto& field = app.structFields[index];
    uint8_t bytes[32] = {};
    std::string error;
    if (field.type != field_type_by_name("pointer") ||
        !read_struct_field(app, base, field.offset, field.type, bytes, &error)) {
        app.addlog("Struct follow failed: " + (error.empty() ? "not a pointer field" : error));
        return false;
    }
    uint64_t pointer = unpack_value<uint64_t>(bytes);
    if (!pointer || pointer > UINTPTR_MAX) { app.addlog("Struct follow failed: invalid pointer address"); return false; }
    app.structBack.push_back(base);
    snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)pointer);
    struct_analyze(app, (uintptr_t)pointer);
    return true;
}

// .hxs layout file: type names (not indices) so the file survives reordering.
bool parse_struct_layout_text(std::string_view text, StructLayoutText& out, std::string* error) {
    try {
        StructLayoutText staged;
        bool header = false;
        bool ok = parse_text_rows(text, kMaxStructText, kMaxStructFields + 2, kMaxMapRowBytes,
            [&](std::string_view row) {
                if (row.empty()) return true;
                if (row == "HEXSTRUCT1") {
                    if (header || !staged.fields.empty()) return input_error(error, "duplicate or misplaced HEXSTRUCT1 header");
                    header = true;
                    return true;
                }
                if (row.front() == '#') {
                    if (row.substr(0, 7) == "#CLASS=") {
                        if (row.size() - 7 > kMaxStructClassBytes) return input_error(error, "class name exceeds 4096 bytes");
                        staged.className.assign(row.substr(7));
                    }
                    return true;
                }
                if (staged.fields.size() >= kMaxStructFields) return input_error(error, "too many Struct fields");
                size_t p1 = row.find('|');
                if (p1 == std::string_view::npos) return input_error(error, "expected offset|type|optional name");
                size_t p2 = row.find('|', p1 + 1);
                uint64_t offset = 0;
                if (!parse_hex_uint(row.substr(0, p1), offset) || offset > INT_MAX)
                    return input_error(error, "Struct offset must be nonnegative hexadecimal at most INT_MAX");
                std::string_view type = row.substr(p1 + 1, p2 == std::string_view::npos ? p2 : p2 - p1 - 1);
                StructField field;
                field.offset = (int)offset;
                field.type = field_type_by_name(type);
                if (!valid_field_type(field.type)) return input_error(error, "unknown Struct type name");
                std::string_view name = p2 == std::string_view::npos ? std::string_view() : row.substr(p2 + 1);
                if (!copy_ui_text(field.name, name)) return input_error(error, "field name exceeds 47 bytes");
                staged.fields.push_back(field); // Order and overlapping interpretations are intentional.
                return true;
            }, error);
        if (!ok) return false;
        if (!header && staged.fields.empty()) return input_error(error, "empty layout requires an explicit HEXSTRUCT1 header");
        out = std::move(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to parse the Struct layout"); }
}

bool serialize_struct_layout_text(const std::vector<StructField>& fields, std::string_view className,
                                         std::string& out, std::string* error) {
    if (fields.size() > kMaxStructFields || className.size() > kMaxStructClassBytes ||
        className.find('\0') != std::string_view::npos || className.find_first_of("\r\n") != std::string_view::npos)
        return input_error(error, "invalid class name or too many Struct fields to save");
    try {
        std::string staged = "HEXSTRUCT1\n";
        if (!className.empty()) { staged += "#CLASS="; staged += className; staged += '\n'; }
        for (const auto& field : fields) {
            std::string_view name;
            if (!valid_field_type(field.type) || field.offset < 0 ||
                !ui_buffer_text(field.name, sizeof(field.name), name) || name.find_first_of("\r\n") != std::string_view::npos)
                return input_error(error, "invalid field type, offset, or name to save");
            char prefix[32];
            int count = snprintf(prefix, sizeof(prefix), "%X|%s|", (unsigned)field.offset, kFieldTypes[field.type].name);
            if (count < 0 || (size_t)count >= sizeof(prefix)) return input_error(error, "field prefix cannot be serialized completely");
            std::string row = prefix;
            row += name;
            if (row.size() > kMaxMapRowBytes || row.size() + 1 > kMaxStructText - staged.size())
                return input_error(error, "serialized layout exceeds a text or physical-row budget");
            staged += row;
            staged += '\n';
        }
        StructLayoutText checked;
        if (!parse_struct_layout_text(staged, checked, error)) return false;
        out.swap(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to serialize the Struct layout"); }
}

bool load_struct_layout_text(App& app, std::string_view text, std::string* error) {
    StructLayoutText staged;
    std::string why;
    auto fail = [&] {
        app.addlog("Struct layout load failed: " + why);
        return input_error(error, why);
    };
    if (!parse_struct_layout_text(text, staged, &why)) return fail();
    try {
        std::string status = std::to_string(staged.fields.size()) + " fields loaded";
        app.structFields.swap(staged.fields);
        app.structClass.swap(staged.className);
        app.structStatus.swap(status);
        cancel_struct_edit(app);
        return true;
    } catch (const std::bad_alloc&) { why = "not enough memory to prepare the layout status"; return fail(); }
}

bool save_struct_layout(App& app, const std::string& path) {
    std::string text, error;
    if (!serialize_struct_layout_text(app.structFields, app.structClass, text, &error) ||
        !hx::save_file(u2w(path), text, &error)) {
        app.addlog("Struct layout save failed: " + error);
        return false;
    }
    return true;
}

bool load_struct_layout(App& app, const std::string& path) {
    std::string text, error;
    if (!hx::read_file(u2w(path), kMaxStructText, text, &error)) {
        app.addlog("Struct layout load failed: " + error);
        return false;
    }
    return load_struct_layout_text(app, text);
}

// Emit a compilable C++ header for the current layout and save it next to the
// executable. The header asserts every offset and the total size at compile
// time, so a wrong offset becomes a build error instead of a silent misread.
// Refuses (and says why) rather than writing code that could not compile.
void struct_export_cpp(App& app) {
    hx::StructSpec spec;
    if (app.structNameBuf[0]) {
        spec.name = app.structNameBuf;
    } else if (!app.structClass.empty()) {
        spec.name = app.structClass;
    } else {
        char name[64];
        snprintf(name, sizeof(name), "Struct_%s", app.structAddr[0] ? app.structAddr : "unknown");
        spec.name = name;
    }
    // The class name from RTTI can contain characters that are not identifiers
    // (namespaces, templates, '<'); reduce it to a safe identifier.
    std::string safe;
    for (char c : spec.name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        safe.push_back(ok ? c : '_');
    }
    if (safe.empty() || (safe[0] >= '0' && safe[0] <= '9')) safe = "S_" + safe;
    spec.name = safe;

    spec.fields.reserve(app.structFields.size());
    for (const auto& f : app.structFields) {
        if (f.type < 0 || f.type >= kFieldTypeCount) continue;
        hx::StructFieldSpec fs;
        fs.offset = f.offset;
        fs.type = kFieldTypes[f.type].name;
        fs.name = f.name;
        spec.fields.push_back(std::move(fs));
    }

    auto result = hx::generate_struct_header(spec);
    if (!result.ok) {
        app.addlog("C++ export refused: " + result.error);
        app.structStatus = "export refused: " + result.error;
        app.toast("C++ export refused - see Log");
        return;
    }
    const std::string defaultFile = "hexforge_struct_" + spec.name + ".h";
    const std::string chosen = pick_file(true, L"C/C++ Header (*.h)\0*.h\0All files\0*.*\0", L"h",
                                         widen(defaultFile).c_str());
    if (chosen.empty()) return;
    std::string error;
    if (!hx::save_file(widen(chosen), result.header, &error)) {
        app.addlog("C++ export failed: " + error);
        app.toast("C++ export failed - see Log");
        return;
    }
    app.structLastExport = chosen;
    app.structStatus = "wrote " + chosen + " (" + std::to_string(result.size) + " bytes)";
    app.addlog("struct C++ header written: " + chosen);
    app.toast("C++ header exported");
}



void draw_struct_tab(App& app) {
    bool attached = app.target.attached();

    // Row 1: target address, analyze, rows, back, and editable struct name.
    ImGui::SetNextItemWidth(185);
    const bool addrEnter = ImGui::InputTextWithHint("##sa", "base address (hex)", app.structAddr,
                                                    sizeof(app.structAddr), ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited()) cancel_struct_edit(app);
    ImGui::SameLine();
    uint64_t baseBits = 0;
    uintptr_t base = parse_hex_uint(app.structAddr, baseBits) && baseBits <= UINTPTR_MAX ? (uintptr_t)baseBits : 0;
    if (app.structEdit >= 0 && !struct_edit_context_valid(app, base)) cancel_struct_edit(app);
    if (!attached || !base) ImGui::BeginDisabled();
    if (ImGui::Button("Analyze") || (addrEnter && attached && base)) {
        struct_analyze(app, base);
        app.addlog("struct analyzed at " + std::string(app.structAddr) + ": " + app.structStatus);
    }
    if (!attached || !base) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Guess a field layout from memory (pointers, floats, ints)\n"
                          "and read the RTTI class name if the object has a vtable.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100);
    ImGui::SliderInt("rows", &app.structRows, 4, 128);
    if (!app.structBack.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("< Back")) {
            uintptr_t prev = app.structBack.back();
            app.structBack.pop_back();
            snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)prev);
            struct_analyze(app, prev);
            base = prev;
        }
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180);
    ImGui::InputTextWithHint("struct name", "e.g. Player", app.structNameBuf, sizeof(app.structNameBuf));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Editable C++ struct name used by Export C++ (auto-filled from RTTI when available).");

    // Row 2: field, layout, cluster, and export actions (never clips at 1280x720).
    if (ImGui::Button("+ field...")) {
        int nextOff = 0;
        if (!app.structFields.empty()) {
            const auto& last = app.structFields.back();
            if (valid_field_type(last.type) && last.offset >= 0 && last.offset <= INT_MAX - kFieldTypes[last.type].size)
                nextOff = last.offset + kFieldTypes[last.type].size;
        }
        snprintf(app.structNewFieldOffBuf, sizeof(app.structNewFieldOffBuf), "%X", nextOff);
        app.structNewFieldType = 0;
        app.structNewFieldName[0] = 0;
        app.structOpenAddPopup = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Add a field with custom hex offset, type, and name.");
    if (app.structOpenAddPopup) {
        ImGui::OpenPopup("Add Struct Field");
        app.structOpenAddPopup = false;
    }
    if (ImGui::BeginPopupModal("Add Struct Field", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::SetNextItemWidth(140);
        ImGui::InputText("Offset (hex)", app.structNewFieldOffBuf, sizeof(app.structNewFieldOffBuf),
                         ImGuiInputTextFlags_CharsHexadecimal);
        const char* curType = valid_field_type(app.structNewFieldType) ? kFieldTypes[app.structNewFieldType].name : "int32";
        ImGui::SetNextItemWidth(140);
        if (ImGui::BeginCombo("Type", curType)) {
            for (int t = 0; t < kFieldTypeCount; ++t)
                if (ImGui::Selectable(kFieldTypes[t].name, t == app.structNewFieldType))
                    app.structNewFieldType = t;
            ImGui::EndCombo();
        }
        ImGui::SetNextItemWidth(220);
        const bool enterAdd = ImGui::InputTextWithHint("Name", "e.g. ammo", app.structNewFieldName,
                                                       sizeof(app.structNewFieldName),
                                                       ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Separator();
        if (ImGui::Button("Cancel", ImVec2(90, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ui_primary_button("Add", ImVec2(90, 0)) || enterAdd) {
            uint64_t offBits = 0;
            if (parse_hex_uint(app.structNewFieldOffBuf, offBits) && offBits <= (uint64_t)INT_MAX &&
                app.structFields.size() < kMaxStructFields && valid_field_type(app.structNewFieldType)) {
                StructField nf;
                nf.offset = (int)offBits;
                nf.type = app.structNewFieldType;
                snprintf(nf.name, sizeof(nf.name), "%s", app.structNewFieldName);
                app.structFields.push_back(nf);
                std::stable_sort(app.structFields.begin(), app.structFields.end(),
                                 [](const StructField& a, const StructField& b) { return a.offset < b.offset; });
                cancel_struct_edit(app);
                ImGui::CloseCurrentPopup();
            } else {
                app.toast("invalid offset or field budget full");
            }
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Save layout...")) {
        std::string p = pick_file(true, L"Hexforge struct layout\0*.hxs\0All files\0*.*\0", L"hxs");
        if (!p.empty() && save_struct_layout(app, p)) {
            app.projectStructPath = widen(p);
            app.addlog("saved struct layout: " + p);
            app.toast("struct layout saved");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Load layout...")) {
        std::string p = pick_file(false, L"Hexforge struct layout\0*.hxs\0All files\0*.*\0", L"hxs");
        if (!p.empty() && load_struct_layout(app, p)) {
            app.projectStructPath = widen(p);
            app.addlog("loaded struct layout: " + p);
            app.toast("struct layout loaded");
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Layouts are per-class, not per-address: name the fields once,\n"
                          "then load them onto any object of that type next session.");
    ImGui::SameLine();
    if (app.structFields.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Export C++...")) struct_export_cpp(app);
    if (app.structFields.empty()) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Choose where to write a compilable C++ header with static_assert(offsetof(...))\n"
                          "and sizeof(). Refuses overlapping or misaligned layouts.");
    ImGui::SameLine();
    if (!attached || !base) ImGui::BeginDisabled();
    if (ImGui::Button("Cluster this object")) {
        if (app.clusterBusy.load()) app.addlog("cluster: a scan is already running");
        else {
            cluster_start(app, base);
            app.pendingTab = "Cluster";
        }
    }
    if (!attached || !base) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Find all same-type objects in writable memory from this object as the seed.");
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { clear_struct_layout(app); app.structBaselineBuf.clear(); }

    // C2: Live Struct Diff & Side-by-Side Instance Compare (ADR-045)
    if (attached && base && !app.structFields.empty()) {
        if (ImGui::SmallButton("Capture Baseline")) {
            size_t maxEnd = 0;
            for (const auto& f : app.structFields) {
                if (valid_field_type(f.type) && f.offset >= 0) {
                    size_t e = (size_t)f.offset + (size_t)kFieldTypes[f.type].size;
                    if (e > maxEnd) maxEnd = e;
                }
            }
            if (maxEnd > 65536) maxEnd = 65536;
            app.structBaselineBuf.assign(maxEnd, 0);
            if (maxEnd > 0) app.target.read(base, app.structBaselineBuf.data(), maxEnd);
            app.toast("struct baseline captured (" + std::to_string(maxEnd) + " B)");
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Capture current struct bytes; act in target to highlight changed fields (ADR-045).");
        if (!app.structBaselineBuf.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear Baseline")) {
                app.structBaselineBuf.clear();
                app.structChangedOnly = false;
            }
            ImGui::SameLine();
            ImGui::Checkbox("Changed only", &app.structChangedOnly);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Split Player vs Enemy...")) ImGui::OpenPopup("Split Player vs Enemy (ADR-062)");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Rank offsets that cleanly distinguish the Player struct from 1..16 Enemy structs\n"
                              "and generate a team-checked God Mode / Damage Multiplier / One-Hit Kill Lua hook.");

        if (ImGui::BeginPopupModal("Split Player vs Enemy (ADR-062)", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            static char spPlayer[32] = "";
            static char spEnemies[256] = "";
            static int spSize = 0x400;
            static int spRecipe = 1;
            static std::vector<hx::SplitCandidate> spResults;
            static std::string spStatus;
            if (!spPlayer[0] && app.structAddr[0]) copy_ui_text(spPlayer, app.structAddr);

            ImGui::SetNextItemWidth(220);
            ImGui::InputTextWithHint("Player base (hex)", "e.g. 1C37A2AE0E0", spPlayer, sizeof(spPlayer),
                                     ImGuiInputTextFlags_CharsHexadecimal);
            ImGui::SetNextItemWidth(360);
            ImGui::InputTextWithHint("Enemy base(s) (comma hex)", "e.g. 1C37B001000, 1C37B002000",
                                     spEnemies, sizeof(spEnemies));
            ImGui::SetNextItemWidth(120);
            ImGui::InputInt("Scan size (bytes)", &spSize, 64, 256);
            if (spSize < 16) spSize = 16;
            if (spSize > (int)hx::kEntitySplitMaxBytes) spSize = (int)hx::kEntitySplitMaxBytes;
            static const char* recipes[] = { "God Mode (Player=0)", "Damage/Def Multiplier", "One-Hit Kill (Enemy)" };
            ImGui::SetNextItemWidth(200);
            ImGui::Combo("Hook recipe", &spRecipe, recipes, 3);

            const bool canSplit = attached && spPlayer[0] && spEnemies[0];
            if (!canSplit) ImGui::BeginDisabled();
            if (ImGui::Button("Find Discriminators", ImVec2(160, 0))) {
                spResults.clear();
                spStatus.clear();
                uint64_t pAddr = 0;
                if (!parse_hex_uint(spPlayer, pAddr) || !pAddr) {
                    spStatus = "invalid Player hex address";
                } else {
                    std::vector<uint8_t> pBuf((size_t)spSize);
                    if (!app.target.read((uintptr_t)pAddr, pBuf.data(), pBuf.size())) {
                        spStatus = "Player base is unreadable";
                    } else {
                        std::vector<std::vector<uint8_t>> eBufs;
                        std::string list(spEnemies);
                        size_t pos = 0;
                        bool readOk = true;
                        while (pos < list.size() && eBufs.size() < hx::kEntitySplitMaxEnemies) {
                            size_t comma = list.find(',', pos);
                            std::string tok = list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                            while (!tok.empty() && std::isspace((unsigned char)tok.front())) tok.erase(tok.begin());
                            while (!tok.empty() && std::isspace((unsigned char)tok.back())) tok.pop_back();
                            if (!tok.empty()) {
                                uint64_t eAddr = 0;
                                std::vector<uint8_t> eb((size_t)spSize);
                                if (!parse_hex_uint(tok, eAddr) || !eAddr ||
                                    !app.target.read((uintptr_t)eAddr, eb.data(), eb.size())) {
                                    spStatus = "refused: enemy address '" + tok + "' is unreadable";
                                    readOk = false;
                                    break;
                                }
                                eBufs.push_back(std::move(eb));
                            }
                            if (comma == std::string::npos) break;
                            pos = comma + 1;
                        }
                        if (readOk && !eBufs.empty()) {
                            spResults = hx::find_entity_split_candidates(pBuf, eBufs, 32);
                            spStatus = "Found " + std::to_string(spResults.size()) + " ranked discriminator(s)";
                        } else if (readOk) {
                            spStatus = "enter at least one enemy hex address";
                        }
                    }
                }
            }
            if (!canSplit) ImGui::EndDisabled();
            if (!spStatus.empty()) ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "%s", spStatus.c_str());

            if (!spResults.empty()) {
                if (ImGui::BeginTable("##spres_tbl", 5,
                                      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                      ImGuiTableFlags_SizingFixedFit,
                                      ImVec2(830, 260))) {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, 95);
                    ImGui::TableSetupColumn("Player", ImGuiTableColumnFlags_WidthFixed, 155);
                    ImGui::TableSetupColumn("Enemy", ImGuiTableColumnFlags_WidthFixed, 155);
                    ImGui::TableSetupColumn("Score / Match", ImGuiTableColumnFlags_WidthFixed, 235);
                    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 115);
                    ImGui::TableHeadersRow();
                    for (size_t ri = 0; ri < spResults.size(); ++ri) {
                        const auto& c = spResults[ri];
                        ImGui::TableNextRow();
                        ImGui::PushID((int)ri);
                        ImGui::TableSetColumnIndex(0);
                        ImGui::Text("+0x%zX (%s)", c.offset, c.width == 8 ? "u64" : "i32");
                        ImGui::TableSetColumnIndex(1);
                        ImGui::Text("0x%llX", (unsigned long long)c.playerVal);
                        ImGui::TableSetColumnIndex(2);
                        ImGui::Text("0x%llX", (unsigned long long)c.enemyVal);
                        ImGui::TableSetColumnIndex(3);
                        ImGui::Text("%d%% %s", c.score > 100 ? 100 : c.score, c.note.c_str());
                        ImGui::TableSetColumnIndex(4);
                        if (ImGui::SmallButton("Copy Lua Hook")) {
                            std::string lua = hx::generate_team_hook_lua("", c, spRecipe);
                            ImGui::SetClipboardText(lua.c_str());
                            app.toast("team-checked Lua hook copied");
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::Separator();
            if (ImGui::Button("Close", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160);
        ImGui::InputTextWithHint("##cmpB", "Compare B (hex addr)", app.structCompareAddr, sizeof(app.structCompareAddr),
                                 ImGuiInputTextFlags_CharsHexadecimal);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Enter a second object's base address (e.g. from Cluster) to compare side-by-side.");
    }

    uintptr_t baseB = 0;
    if (app.structCompareAddr[0]) {
        uint64_t pb = 0;
        if (parse_hex_uint(app.structCompareAddr, pb) && pb <= UINTPTR_MAX) baseB = (uintptr_t)pb;
    }

    if (!app.structClass.empty()) {
        ImGui::TextColored(accent_color(app.accent), "RTTI class %s", app.structClass.c_str());
        ImGui::SameLine();
    }
    ImGui::TextDisabled("%s", app.structStatus.empty()
                                  ? "Name the fields you identify, then save the layout or export a C++ header."
                                  : app.structStatus.c_str());
    ImGui::Separator();
    if (!attached) { ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Attach to a target first."); return; }
    if (!base && app.structFields.empty()) {
        ImGui::TextDisabled("Enter a base address (e.g. a Pointer Scan result or a Hex address).");
        return;
    }
    if (!base && !app.structFields.empty()) {
        ImGui::TextColored(ImVec4(0.42f, 0.78f, 0.95f, 1.0f),
                           "%zu template field(s) loaded - paste a live base address above to read live values.",
                           app.structFields.size());
    }
    if (app.structFields.empty()) {
        ImGui::TextDisabled("Click Analyze to lay this object out, or '+ field...' to build it by hand.");
        return;
    }

    // ── Bounded Region Timeline & Hard-Logic Discovery (ADR-056) ─────────────
    if (ImGui::CollapsingHeader("Region Timeline & Hard-Logic Finder (0..1 floats / small enums)")) {
        static hx::RegionTimeline tl;
        static int tlSize = 512;
        static int tlFrameSel = 0;
        static bool tlAuto = false;
        static uint64_t tlNextMs = 0;
        ImGui::BeginChild("##tlbox", ImVec2(0, 150), ImGuiChildFlags_Borders);
        ImGui::SetNextItemWidth(110);
        ImGui::InputInt("Bytes##tl", &tlSize, 64, 256);
        if (tlSize < 16) tlSize = 16;
        if (tlSize > (int)hx::kTimelineMaxRegionBytes) tlSize = (int)hx::kTimelineMaxRegionBytes;
        ImGui::SameLine();
        const bool canCap = attached && base != 0;
        if (!canCap) ImGui::BeginDisabled();
        auto capture_tl_frame = [&]() {
            if (tl.base() != base || tl.region_size() != (size_t)tlSize)
                tl.configure(base, (size_t)tlSize);
            std::vector<uint8_t> buf((size_t)tlSize);
            if (app.target.read(base, buf.data(), buf.size())) {
                tl.push_frame(GetTickCount64(), buf.data(), buf.size());
                tlFrameSel = (int)tl.frame_count() - 1;
            }
        };
        if (ImGui::SmallButton("Record Frame")) capture_tl_frame();
        ImGui::SameLine();
        ImGui::Checkbox("Auto 5 Hz", &tlAuto);
        if (tlAuto && GetTickCount64() >= tlNextMs) {
            tlNextMs = GetTickCount64() + 200;
            capture_tl_frame();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear##tl")) { tl.clear(); tlFrameSel = 0; tlAuto = false; }
        if (!canCap) ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("Frames: %zu / %zu", tl.frame_count(), hx::kTimelineMaxFrames);
        if (tl.frame_count() >= 2) {
            if (tlFrameSel < 1) tlFrameSel = 1;
            if (tlFrameSel >= (int)tl.frame_count()) tlFrameSel = (int)tl.frame_count() - 1;
            ImGui::SetNextItemWidth(260);
            ImGui::SliderInt("Scrub Frame (vs prev)", &tlFrameSel, 1, (int)tl.frame_count() - 1);
            auto deltas = tl.diff_frames((size_t)(tlFrameSel - 1), (size_t)tlFrameSel, 32);
            if (deltas.empty()) {
                ImGui::TextDisabled("No 4-byte changes between frame %d and %d.", tlFrameSel - 1, tlFrameSel);
            } else {
                for (const auto& d : deltas) {
                    ImGui::BulletText("+0x%zX: u32 %u -> %u  |  f32 %.4g -> %.4g",
                                      d.offset, d.oldU32, d.newU32, d.oldF32, d.newF32);
                }
            }
        } else if (tl.frame_count() == 1) {
            const auto* f0 = tl.frame(0);
            if (f0) {
                auto nf = hx::find_normalized_floats(f0->bytes.data(), f0->bytes.size(), 0.001f, 1.0f, 12);
                auto se = hx::find_small_enums(f0->bytes.data(), f0->bytes.size(), 1, 20, 12);
                ImGui::TextDisabled("Hard-logic candidates in frame 0: %zu normalized floats (0..1), %zu small enums (1..20)",
                                    nf.size(), se.size());
            }
        } else {
            ImGui::TextDisabled("Click Record Frame (or tick Auto 5 Hz) to capture live struct deltas without a debugger.");
        }
        ImGui::EndChild();
    }

    ImGui::BeginChild("struct", ImVec2(0, 0), true);
    if (ImGui::BeginTable("st", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                      ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, 84);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 102);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 190);
        ImGui::TableSetupColumn("Value (live)", ImGuiTableColumnFlags_WidthStretch, 260);
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 170);
        ImGui::TableHeadersRow();

        int removeIdx = -1, followIdx = -1;
        for (size_t i = 0; i < app.structFields.size(); ++i) {
            auto& fl = app.structFields[i];
            uintptr_t addr = 0;
            bool spanOk = struct_field_span(base, fl.offset, fl.type, addr);
            bool baselineChanged = false;
            bool instanceBDiffers = false;
            std::string valBText;
            if (spanOk && valid_field_type(fl.type)) {
                const size_t fsz = (size_t)kFieldTypes[fl.type].size;
                uint8_t curBytes[16] = {};
                const size_t readN = fsz <= sizeof(curBytes) ? fsz : sizeof(curBytes);
                bool curOk = app.target.read(addr, curBytes, readN);
                if (curOk && !app.structBaselineBuf.empty() && fl.offset >= 0 &&
                    (size_t)fl.offset + readN <= app.structBaselineBuf.size()) {
                    baselineChanged = hx::struct_bytes_differ(curBytes, app.structBaselineBuf.data() + fl.offset, readN);
                }
                if (baseB) {
                    uintptr_t addrB = 0;
                    if (struct_field_span(baseB, fl.offset, fl.type, addrB)) {
                        uint8_t bBytes[16] = {};
                        if (app.target.read(addrB, bBytes, readN) && curOk)
                            instanceBDiffers = hx::struct_bytes_differ(curBytes, bBytes, readN);
                        valBText = struct_field_text(app, baseB, fl.offset, fl.type);
                    }
                }
            }
            if (app.structChangedOnly && !app.structBaselineBuf.empty() && !baselineChanged) continue;
            ImGui::TableNextRow();
            if (baselineChanged)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(255, 180, 60, 42));
            else if (instanceBDiffers)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(56, 189, 248, 38));
            ImGui::PushID((int)(9000 + i));

            ImGui::TableSetColumnIndex(0);
            char offBuf[16];
            snprintf(offBuf, sizeof(offBuf), "%X", fl.offset);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("##off", offBuf, sizeof(offBuf),
                                 ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue)) {
                uint64_t parsedOff = 0;
                if (parse_hex_uint(offBuf, parsedOff) && parsedOff <= (uint64_t)INT_MAX) {
                    fl.offset = (int)parsedOff;
                    cancel_struct_edit(app);
                }
            }
            spanOk = struct_field_span(base, fl.offset, fl.type, addr);
            if (spanOk && ImGui::IsItemHovered())
                ImGui::SetTooltip("Hex offset +0x%X (live address %016llX). Press Enter to apply.",
                                  fl.offset, (unsigned long long)addr);

            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##ty", valid_field_type(fl.type) ? kFieldTypes[fl.type].name : "invalid")) {
                for (int t = 0; t < kFieldTypeCount; ++t)
                    if (ImGui::Selectable(kFieldTypes[t].name, t == fl.type) && fl.type != t) {
                        fl.type = t;
                        cancel_struct_edit(app);
                    }
                ImGui::EndCombo();
            }
            spanOk = struct_field_span(base, fl.offset, fl.type, addr);

            ImGui::TableSetColumnIndex(2);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##nm", "name it", fl.name, sizeof(fl.name));

            ImGui::TableSetColumnIndex(3);
            std::string liveVal = spanOk ? struct_field_text(app, base, fl.offset, fl.type) : "invalid type/offset/span";
            if (baseB && !valBText.empty()) {
                liveVal += "  |  B: " + valBText;
                if (instanceBDiffers) liveVal += " *";
            }
            if (baselineChanged) liveVal += "  [CHANGED]";
            if (!spanOk) {
                ImGui::TextDisabled("%s", liveVal.c_str());
            } else if (app.structEdit == (int)i) {
                ImGui::SetNextItemWidth(-28);
                if (ImGui::InputText("##ev", app.structEditBuf, sizeof(app.structEditBuf),
                                     ImGuiInputTextFlags_EnterReturnsTrue)) commit_struct_edit(app, base);
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) cancel_struct_edit(app);
            } else {
                ImGui::Selectable(liveVal.c_str(), false,
                                  ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s\nAddress: %016llX (+0x%X)\nDouble-click to edit, right-click for actions.",
                                      liveVal.c_str(), (unsigned long long)addr, fl.offset);
                    if (ImGui::IsMouseDoubleClicked(0)) begin_struct_edit(app, i, base);
                }
                if (ImGui::BeginPopupContextItem("fctx")) {
                    if (ImGui::MenuItem("Copy value", nullptr, false, spanOk)) {
                        ImGui::SetClipboardText(liveVal.c_str());
                        app.toast("value copied");
                    }
                    if (ImGui::MenuItem("Copy address", nullptr, false, spanOk)) {
                        char b[32];
                        snprintf(b, sizeof(b), "%016llX", (unsigned long long)addr);
                        ImGui::SetClipboardText(b);
                        app.toast("address copied");
                    }
                    if (ImGui::MenuItem("Copy offset")) {
                        char b[32];
                        snprintf(b, sizeof(b), "0x%X", fl.offset);
                        ImGui::SetClipboardText(b);
                        app.toast("offset copied");
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Edit value", nullptr, false, spanOk)) begin_struct_edit(app, i, base);
                    if (ImGui::MenuItem("Add to Trainer", nullptr, false, spanOk)) {
                        int st = -1;
                        std::string error;
                        if (!struct_trainer_type(fl.type, st, &error)) {
                            app.addlog("Struct Trainer conversion failed: " + error);
                            app.toast("Struct type cannot be exported - see Log");
                        } else {
                            size_t previous = app.cheats.size();
                            add_cheat_from(app, addr, st);
                            if (app.cheats.size() > previous && !app.cheats.empty() && fl.name[0])
                                copy_ui_text(app.cheats.back().label, fl.name);
                        }
                    }
                    if (ImGui::MenuItem("Watch who writes this", nullptr, false, spanOk)) {
                        snprintf(app.watchAddr, sizeof(app.watchAddr), "%llX", (unsigned long long)addr);
                        app.pendingTab = "Find Writes";
                    }
                    ImGui::EndPopup();
                }
            }

            ImGui::TableSetColumnIndex(4);
            ImGui::BeginDisabled(!spanOk);
            if (ImGui::SmallButton("Copy")) {
                ImGui::SetClipboardText(liveVal.c_str());
                app.toast("value copied");
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Copy live value to clipboard.");
            ImGui::SameLine();
            if (fl.type == field_type_by_name("pointer")) {
                if (ImGui::SmallButton("Follow")) followIdx = (int)i;
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("Hex")) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)addr);
                app.pendingTab = "Hex";
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();

        bool followed = followIdx >= 0 && follow_struct_field(app, base, (size_t)followIdx);
        // A successful Follow replaced the layout; pending indices belonged to the old one.
        if (!followed && removeIdx >= 0) struct_remove_field(app, (size_t)removeIdx);
    }
    ImGui::EndChild();
}
