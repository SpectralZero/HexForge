#include "struct_codegen.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>

namespace hx {

namespace {

struct TypeInfo {
    const char* name;
    const char* cpp;
    size_t size;
    size_t align;
};

// Mirrors the dissector's vocabulary. Sizes match what the tool reads from the
// target, so a generated struct is the same shape as the live layout.
const TypeInfo kTypes[] = {
    { "int32",   "int32_t",   4, 4 },
    { "uint32",  "uint32_t",  4, 4 },
    { "float",   "float",     4, 4 },
    { "int64",   "int64_t",   8, 8 },
    { "uint64",  "uint64_t",  8, 8 },
    { "double",  "double",    8, 8 },
    { "pointer", "uintptr_t", 8, 8 },
    { "int16",   "int16_t",   2, 2 },
    { "uint16",  "uint16_t",  2, 2 },
    { "int8",    "int8_t",    1, 1 },
    { "uint8",   "uint8_t",   1, 1 },
    { "bool",    "bool",      1, 1 },
    { "vec3",    "float",     12, 4 },   // float[3]; alignment of the element
    { "string",  "char",      32, 1 },   // char[32]
    { "hex64",   "uint64_t",  8, 8 },
};

const TypeInfo* find_type(std::string_view name) {
    for (const auto& t : kTypes)
        if (name == t.name) return &t;
    return nullptr;
}

constexpr size_t kMaxFields = 16384;
constexpr size_t kMaxSize = 1u << 20;   // 1 MiB is far past any real object
constexpr size_t kMaxNameLen = 64;

bool valid_identifier(std::string_view text, bool allow_leading_digits) {
    if (text.empty() || text.size() > kMaxNameLen) return false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        const bool digit = (c >= '0' && c <= '9');
        if (alpha) continue;
        if (digit && (allow_leading_digits || i > 0)) continue;
        return false;
    }
    return true;
}

// A field label may be empty; the generator then invents "field_<offset>".
std::string field_identifier(const StructFieldSpec& field, size_t index) {
    (void)index;
    if (!field.name.empty()) return field.name;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "field_%zX", static_cast<size_t>(field.offset));
    return buf;
}

std::string hex_offset(size_t value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%zX", value);
    return buf;
}

} // namespace

const char* struct_refusal_name(StructRefusal refusal) noexcept {
    switch (refusal) {
        case StructRefusal::None: return "none";
        case StructRefusal::NoFields: return "no fields";
        case StructRefusal::TooManyFields: return "too many fields";
        case StructRefusal::InvalidStructName: return "invalid struct name";
        case StructRefusal::InvalidFieldName: return "invalid field name";
        case StructRefusal::DuplicateFieldName: return "duplicate field name";
        case StructRefusal::UnknownType: return "unknown field type";
        case StructRefusal::NegativeOffset: return "negative offset";
        case StructRefusal::UnalignedOffset: return "unaligned offset";
        case StructRefusal::OutOfOrder: return "fields out of order";
        case StructRefusal::OverlappingFields: return "overlapping fields";
        case StructRefusal::SizeTooSmall: return "size smaller than the last field";
        case StructRefusal::SizeTooLarge: return "size too large";
    }
    return "unknown";
}

const char* struct_cpp_type(std::string_view field_type) noexcept {
    const TypeInfo* t = find_type(field_type);
    return t ? t->cpp : nullptr;
}

size_t struct_cpp_alignment(std::string_view field_type) noexcept {
    const TypeInfo* t = find_type(field_type);
    return t ? t->align : 1;
}

size_t struct_cpp_size(std::string_view field_type) noexcept {
    const TypeInfo* t = find_type(field_type);
    return t ? t->size : 0;
}

StructCodegenResult generate_struct_header(const StructSpec& spec) {
    StructCodegenResult result;
    auto refuse = [&](StructRefusal why, const std::string& detail) {
        result.ok = false;
        result.refusal = why;
        result.error = std::string(struct_refusal_name(why));
        if (!detail.empty()) result.error += ": " + detail;
        return result;
    };

    if (spec.fields.empty()) return refuse(StructRefusal::NoFields, spec.name);
    if (spec.fields.size() > kMaxFields) return refuse(StructRefusal::TooManyFields, spec.name);
    if (!valid_identifier(spec.name, false))
        return refuse(StructRefusal::InvalidStructName, spec.name);

    // Validate names first so a duplicate is reported as a name problem rather
    // than accidentally as a layout problem.
    std::set<std::string> seen;
    std::vector<std::string> names;
    names.reserve(spec.fields.size());
    for (size_t i = 0; i < spec.fields.size(); ++i) {
        const std::string name = field_identifier(spec.fields[i], i);
        if (!valid_identifier(name, false))
            return refuse(StructRefusal::InvalidFieldName,
                          "field " + std::to_string(i) + " '" + name + "'");
        if (!seen.insert(name).second)
            return refuse(StructRefusal::DuplicateFieldName, name);
        names.push_back(name);
    }

    struct Placed {
        size_t offset;
        size_t size;
        size_t align;
        std::string cpp;
        std::string name;
        std::string type_name;
    };
    std::vector<Placed> placed;
    placed.reserve(spec.fields.size());

    size_t cursor = 0;
    for (size_t i = 0; i < spec.fields.size(); ++i) {
        const StructFieldSpec& field = spec.fields[i];
        const TypeInfo* type = find_type(field.type);
        if (!type) return refuse(StructRefusal::UnknownType,
                                 "field '" + names[i] + "' type '" + field.type + "'");
        if (field.offset < 0) return refuse(StructRefusal::NegativeOffset, names[i]);

        const size_t offset = static_cast<size_t>(field.offset);
        if (!spec.packed && type->align > 1 && offset % type->align != 0)
            return refuse(StructRefusal::UnalignedOffset,
                          names[i] + " at " + hex_offset(offset) + " needs " +
                              std::to_string(type->align) + "-byte alignment");
        if (!placed.empty() && offset < placed.back().offset)
            return refuse(StructRefusal::OutOfOrder,
                          names[i] + " at " + hex_offset(offset) + " precedes " +
                              placed.back().name + " at " + hex_offset(placed.back().offset));
        if (offset < cursor)
            return refuse(StructRefusal::OverlappingFields,
                          names[i] + " at " + hex_offset(offset) + " starts inside the previous field "
                          "which ends at " + hex_offset(cursor));

        placed.push_back({ offset, type->size, type->align, type->cpp, names[i], type->name });
        cursor = offset + type->size;
    }

    size_t total = spec.size ? spec.size : cursor;
    if (total < cursor) return refuse(StructRefusal::SizeTooSmall,
                                      names.back() + " ends at " + hex_offset(cursor));
    if (total > kMaxSize) return refuse(StructRefusal::SizeTooLarge, hex_offset(total));
    // A declared size must be able to hold the trailing padding a real compiler
    // inserts, so require it to be a multiple of the largest alignment.
    size_t maxAlign = 1;
    for (const auto& p : placed) maxAlign = (std::max)(maxAlign, p.align);
    if (!spec.packed && maxAlign > 1 && total % maxAlign != 0)
        return refuse(StructRefusal::SizeTooSmall,
                      "declared size " + hex_offset(total) + " is not a multiple of alignment " +
                          std::to_string(maxAlign));

    // ── emit ──
    std::string out;
    out += "// Generated by HexForge. Layout is asserted at compile time; do not\n";
    out += "// hand-edit offsets here, change the dissector and regenerate.\n";
    out += "#pragma once\n";
    out += "#include <cstddef>\n";
    out += "#include <cstdint>\n\n";
    if (spec.packed) out += "#pragma pack(push, 1)\n";
    out += "struct " + spec.name + " {\n";

    size_t emitted = 0;
    for (const auto& p : placed) {
        if (p.offset > emitted) {
            out += "    std::uint8_t pad_" + hex_offset(emitted) + "[" +
                   std::to_string(p.offset - emitted) + "];\n";
            emitted = p.offset;
        }
        std::string decl = p.cpp + " " + p.name;
        if (p.type_name == "vec3") decl += "[3]";
        else if (p.type_name == "string") decl += "[32]";
        out += "    " + decl + ";\n";
        emitted += p.size;
    }
    if (total > emitted)
        out += "    std::uint8_t pad_" + hex_offset(emitted) + "[" +
               std::to_string(total - emitted) + "];\n";
    out += "};\n";
    if (spec.packed) out += "#pragma pack(pop)\n";

    out += "\nstatic_assert(sizeof(" + spec.name + ") == " + std::to_string(total) +
           ", \"HexForge struct " + spec.name + ": total size changed\");\n";
    for (const auto& p : placed) {
        out += "static_assert(offsetof(" + spec.name + ", " + p.name + ") == " +
               std::to_string(p.offset) + ", \"HexForge struct " + spec.name + "." + p.name +
               ": offset changed\");\n";
    }

    result.ok = true;
    result.refusal = StructRefusal::None;
    result.size = total;
    result.header = std::move(out);
    return result;
}

} // namespace hx
