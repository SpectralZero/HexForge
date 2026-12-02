// HF_VENDOR_SPIKE smoke test: does the vendored asmjit header compile with this
// toolchain? Links nothing; included by an OBJECT library that is never installed.
// asmjit/asmjit.h is an upstream 0-byte amalgamation placeholder, so the real
// entry point is <asmjit/core.h> plus <asmjit/x86.h>.
#include <asmjit/core.h>
#include <asmjit/x86.h>

int hf_vendor_smoke_asmjit_symbol(void) {
    asmjit::CodeHolder code;
    asmjit::JitRuntime runtime;
    if (code.init(runtime.environment()) != asmjit::Error::kOk) return 1;
    return 0;
}
