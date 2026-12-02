#pragma once

// Test support for the Phase E struct code generator.
//
// The generator's promise is "the emitted header compiles and asserts the real
// offsets". To test that without invoking a compiler at test time, the golden
// header next to this file is the generator's exact output for the spec below,
// and it is compiled into this test binary. If the emitter ever changes shape,
// the golden file is included and its static_asserts run at compile time; if the
// generator's output drifts from the golden file, the text comparison fails.
//
// Regenerating the golden file is a deliberate act: update the spec here, run
// the generator, paste its output, and update the expected-text assertion.

#include "../tool/struct_codegen.hpp"

namespace hx::test {

inline StructSpec golden_struct_spec() {
    StructSpec spec;
    spec.name = "PlayerSample";
    spec.size = 0x48;
    spec.packed = false;
    spec.fields = {
        { 0x00, "pointer", "vtable" },
        { 0x08, "int32",   "health" },
        { 0x0C, "float",   "stamina" },
        { 0x10, "vec3",    "position" },
        { 0x1C, "uint32",  "flags" },
        { 0x20, "int64",   "money" },
        { 0x28, "string",  "name" },
    };
    return spec;
}

} // namespace hx::test
