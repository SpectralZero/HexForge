// autoasm.hpp — Cheat-Engine-style auto assembler for the Hexforge tool.
//
// Turns a text script into real code patches in the attached process:
//
//   [ENABLE]
//   alloc(newmem, 256, "re3.exe"+D79622)   // code cave near the patch site
//   label(returnhere)
//
//   newmem:
//     db 89 81 14 00 00 00                 // original six-byte store (example)
//     mov dword ptr [rcx+14], 999           // your custom logic
//     jmp returnhere
//
//   "re3.exe"+D79622:
//     jmp newmem
//     nop
//
//   returnhere:
//   [DISABLE]
//
// Everything written outside a cave is captured first, so Disable restores the
// original bytes exactly and frees the caves — no [DISABLE] body required.
//
// Instruction encoding is done by the dependency-free encoder in
// include/umf/umf_asm.h (unit-tested against Zydis), so this layer only deals
// with symbols, addresses and memory.
#pragma once

#include "backend.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

struct AsmResult {
    bool ok = false;
    std::string error;                 // human-readable failure reason
    int line = 0;                      // 1-based source line (0 = not line-specific)
    std::vector<std::string> notes;    // symbols/patches, for the UI
};

// A script that is currently applied; holds everything needed to undo it.
struct ActiveScript {
    uint32_t pid = 0;                  // ownership: never restore into another process
    std::string name;
    std::string source;
    std::vector<std::pair<uintptr_t, std::vector<uint8_t>>> restore;  // game bytes to put back
    std::vector<uintptr_t> allocs;                                    // caves to free
    std::vector<std::string> notes;
};

// Assemble + apply the [ENABLE] section. On failure, rollback is attempted.
// If rollback cannot complete, `out` retains the undo state and caves so the
// caller can report the failure and retry Disable instead of losing ownership.
// With `dry` = true no existing target bytes are patched: temporary caves are allocated so
// addresses are realistic, the script is fully assembled and validated, then the
// caves are released again. Use it for a "Check" button.
// `active` (optional) is the list of already-applied scripts. If the new script
// would patch bytes another script already patched, it is refused — otherwise
// disabling them out of order could leave a jump into freed memory.
bool asm_enable(Target& t, const std::string& src, const std::string& name,
                ActiveScript& out, AsmResult& res, bool dry = false,
                const std::vector<ActiveScript>* active = nullptr);

// Restore original bytes (reverse order), then free caves. A failed restore
// retains the remaining undo records and all caves; return false and retry later.
bool asm_disable(Target& t, ActiveScript& s, std::string* error = nullptr);

// Assemble a block of plain instruction lines at `at` (no symbols/directives).
bool asm_block(const std::string& src, uintptr_t at, std::vector<uint8_t>& out, AsmResult& res);

// Build a ready-to-edit code-cave script that detours the instruction at `addr`.
// `len` is the size of the patch region and `origLines` holds the original
// instructions already expressed as assembler lines (indented, newline
// terminated). The caller produces those: raw `db` bytes are only safe for
// position-independent instructions, so a relative jmp/call/jcc has to be
// re-emitted with an absolute target before it can run from a cave.
// `site` is how to name the address in the script (e.g. "\"re3.exe\"+D79622",
// or "" to use a raw hex address).
std::string asm_cave_template(uintptr_t addr, int len, const std::string& origLines,
                              const std::string& site);

} // namespace hx
