// HF_VENDOR_SPIKE smoke test: does the vendored safetyhook header compile with
// this toolchain? Links nothing; included by an OBJECT library that is never
// installed. It intentionally does not create a hook.
#include <safetyhook.hpp>

int hf_vendor_smoke_safetyhook_symbol() {
    safetyhook::Context context{};
    (void)context;
    return 0;
}
