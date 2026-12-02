// Phase E: struct header code generation.
//
// Gate: "generated offsetof/sizeof assertions compile; layout cycle/overlap
// refusal". The golden header (tests/generated/player_sample_golden.h) is
// compiled into this binary, so its static_asserts are checked by the compiler.
// These checks prove the generator reproduces that exact header, refuses bad
// layouts with a specific reason, and is deterministic.
#include "test_struct_codegen.hpp"
#include "generated/player_sample_golden.h"

#include "../tool/struct_codegen.hpp"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string read_text_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::string();
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

// The golden file is a checked-in artifact; if it is missing (fresh checkout
// without it) the layout checks below still run, so the suite never reports a
// silently reduced gate.
// The golden file lives in the source tree (tests/generated) so it is reviewed
// and committed, not in a build directory that gets wiped.
std::string golden_path(const std::wstring&) {
#ifdef HX_SOURCE_DIR
    return std::string(HX_SOURCE_DIR) + "/tests/generated/player_sample_golden.h";
#else
    return "tests/generated/player_sample_golden.h";
#endif
}

} // namespace

void test_struct_codegen(const std::wstring& directory,
                              const std::function<void(bool, const std::string&)>& check) {
    using namespace hx::test;

    // ── the compiled golden header is the real proof ──
    // Reaching here at all means every static_assert in the golden header held;
    // Reaching here at all means every static_assert in the golden header held;
    // restate them at runtime so the log shows what was verified.
    check(sizeof(PlayerSample) == 72, "codegen: golden header asserts sizeof(PlayerSample) == 72");
    check(offsetof(PlayerSample, health) == 8 && offsetof(PlayerSample, money) == 32 &&
              offsetof(PlayerSample, name) == 40,
          "codegen: golden header asserts the offsets it declares");
    // ── generator reproduces the golden header ──
    auto generated = hx::generate_struct_header(golden_struct_spec());
    check(generated.ok, "codegen: golden spec generates: " + generated.error);
    check(generated.size == 72, "codegen: resolved size is 72");

    if (std::getenv("HX_WRITE_GOLDEN")) {
        std::ofstream out(golden_path(directory), std::ios::binary);
        out << generated.header;
        check(true, "codegen: golden header written for review");
        return;
    }

    std::string golden = read_text_file(golden_path(directory));
    if (golden.empty()) {
        check(false, "codegen: golden header missing at tests/generated/player_sample_golden.h");
    } else {
        check(generated.header == golden,
              "codegen: emitted header is byte-identical to the compiled golden file");
        if (generated.header != golden) {
            // Leave the actual output next to the golden file for a diff.
            std::ofstream out(golden_path(directory) + ".actual", std::ios::binary);
            out << generated.header;
        }
    }

    // ── determinism ──
    auto again = hx::generate_struct_header(golden_struct_spec());
    check(again.header == generated.header, "codegen: output is deterministic for the same spec");

    // ── named refusals, each with the offending field ──
    auto refuse = [&](const char* label, hx::StructSpec spec, hx::StructRefusal expected) {
        auto result = hx::generate_struct_header(spec);
        check(!result.ok && result.refusal == expected && !result.error.empty() && result.header.empty(),
              std::string("codegen refuses ") + label + ": " + result.error);
    };

    auto base = golden_struct_spec();

    { auto s = base; s.fields = {}; refuse("an empty field list", s, hx::StructRefusal::NoFields); }
    { auto s = base; s.name = "has space"; refuse("an invalid struct name", s, hx::StructRefusal::InvalidStructName); }
    { auto s = base; s.name = ""; refuse("an empty struct name", s, hx::StructRefusal::InvalidStructName); }
    { auto s = base; s.name = "9lives"; refuse("a struct name starting with a digit", s, hx::StructRefusal::InvalidStructName); }
    { auto s = base; s.fields[1].name = "9bad"; refuse("a field name starting with a digit", s, hx::StructRefusal::InvalidFieldName); }
    { auto s = base; s.fields[1].name = "vtable"; refuse("a duplicate field name", s, hx::StructRefusal::DuplicateFieldName); }
    { auto s = base; s.fields[1].type = "uint128"; refuse("an unknown field type", s, hx::StructRefusal::UnknownType); }
    { auto s = base; s.fields[1].offset = -4; refuse("a negative offset", s, hx::StructRefusal::NegativeOffset); }
    { auto s = base; s.fields[1].offset = 6; s.fields[1].type = "int32";
      refuse("a field whose offset violates its alignment", s, hx::StructRefusal::UnalignedOffset); }
    { auto s = base; std::swap(s.fields[1], s.fields[2]);
      refuse("fields listed out of order", s, hx::StructRefusal::OutOfOrder); }
    { auto s = base; s.fields[3].offset = 0x0C;
      refuse("a field overlapping the previous one", s, hx::StructRefusal::OverlappingFields); }
    { auto s = base; s.size = 0x18;
      refuse("a declared size smaller than the last field", s, hx::StructRefusal::SizeTooSmall); }
    { auto s = base; s.size = 0x4C;
      refuse("a declared size that is not alignment-multiple", s, hx::StructRefusal::SizeTooSmall); }
    { auto s = base; s.size = (1u << 21);
      refuse("an absurd declared size", s, hx::StructRefusal::SizeTooLarge); }

    // ── a packed spec stays legal at any offset ──
    {
        hx::StructSpec packed;
        packed.name = "PackedThing";
        packed.packed = true;
        packed.fields = { { 0, "uint8", "a" }, { 1, "uint64", "b" }, { 9, "uint8", "c" } };
        auto result = hx::generate_struct_header(packed);
        check(result.ok && result.size == 10 &&
                  result.header.find("#pragma pack(push, 1)") != std::string::npos &&
                  result.header.find("static_assert(offsetof(PackedThing, b) == 1") != std::string::npos,
              "codegen: a packed spec allows an unaligned int64 and emits the pack pragma: " + result.error);
    }

    // ── unnamed fields get deterministic synthetic identifiers ──
    {
        hx::StructSpec unnamed = base;
        for (auto& f : unnamed.fields) f.name.clear();
        auto result = hx::generate_struct_header(unnamed);
        check(result.ok && result.header.find("offsetof(PlayerSample, field_0) == 0") != std::string::npos &&
                  result.header.find("offsetof(PlayerSample, field_28) == 40") != std::string::npos,
              "codegen: unnamed fields emit field_<offset> identifiers");
    }

    // ── type vocabulary is exposed consistently ──
    check(hx::struct_cpp_type("pointer") && std::strcmp(hx::struct_cpp_type("pointer"), "uintptr_t") == 0 &&
              hx::struct_cpp_size("vec3") == 12 && hx::struct_cpp_alignment("double") == 8 &&
              hx::struct_cpp_type("nope") == nullptr,
          "codegen: type vocabulary reports size/alignment and rejects unknown names");
}
