#pragma once

// Struct header code generation (Phase E).
//
// Turns the dissector's field list into a compilable C++ struct whose layout is
// asserted at compile time. The value is that a wrong offset becomes a build
// error rather than a quiet misread at runtime: the emitted header carries
// `static_assert(offsetof(T, name) == N)` and `static_assert(sizeof(T) == N)`.
//
// This module is deliberately pure: no target handle, no globals, no I/O. That
// makes the "generated code compiles and asserts offsets" gate testable without
// a live process, and makes layout refusal (overlap, bad alignment, out of
// order, duplicate names) a decision the code can defend.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hx {

// One field, in the same vocabulary the dissector uses.
struct StructFieldSpec {
    int offset = 0;
    std::string type;   // "int32", "float", "pointer", "vec3", ...
    std::string name;   // identifier; may be empty (the generator names it)
};

struct StructSpec {
    std::string name;                 // struct type name
    std::vector<StructFieldSpec> fields;
    size_t size = 0;                  // total size; 0 = derive from the last field
    bool packed = false;              // emit #pragma pack(push, 1)
};

enum class StructRefusal {
    None,
    NoFields,
    TooManyFields,
    InvalidStructName,
    InvalidFieldName,
    DuplicateFieldName,
    UnknownType,
    NegativeOffset,
    UnalignedOffset,
    OutOfOrder,
    OverlappingFields,
    SizeTooSmall,
    SizeTooLarge,
};

const char* struct_refusal_name(StructRefusal refusal) noexcept;

struct StructCodegenResult {
    bool ok = false;
    StructRefusal refusal = StructRefusal::None;
    std::string error;      // human-readable, names the offending field
    std::string header;     // emitted C++ when ok
    size_t size = 0;        // resolved total size
};

// Validate the layout and emit the header. Refuses rather than emitting code
// that would not compile or would assert a wrong offset.
StructCodegenResult generate_struct_header(const StructSpec& spec);

// C++ type used for each supported field name, or nullptr if unsupported.
// Also reports the type's natural alignment, which is what the offset check
// uses for non-packed layouts.
const char* struct_cpp_type(std::string_view field_type) noexcept;
size_t struct_cpp_alignment(std::string_view field_type) noexcept;
size_t struct_cpp_size(std::string_view field_type) noexcept;

} // namespace hx
