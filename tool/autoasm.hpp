// autoasm.hpp — auto assembler for the Hexforge tool.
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
// original bytes exactly and retires published caves until target exit. No
// [DISABLE] body is required; ordinary stack/RIP checks cannot prove safe free.
//
// Instruction encoding is done by the dependency-free encoder in
// include/umf/umf_asm.h (unit-tested against Zydis), so this layer only deals
// with symbols, addresses and memory.
#pragma once

#include "backend.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hx {

struct AsmResult {
    bool ok = false;
    std::string error;                 // human-readable failure reason
    int line = 0;                      // 1-based source line (0 = not line-specific)
    std::vector<std::string> notes;    // symbols/patches, for the UI
};

inline constexpr size_t kMaxAsmSource = 1u << 20;
inline constexpr size_t kMaxAsmLines = 65536;
inline constexpr size_t kMaxAsmAllocBytes = 64u << 20;

struct ScriptAllocation {
    uintptr_t addr = 0;
    size_t size = 0;                   // declared writable cave extent
    size_t span = 0;                   // page-rounded ownership, including padding
};

struct ScriptPatchState;

// A script that is currently applied; holds everything needed to undo it.
struct ActiveScript {
    uint32_t pid = 0;                  // ownership: never restore into another process
    uint64_t sessionID = 0;            // exact held attachment, not merely a reusable PID
    uint64_t scriptID = 0;             // immutable live owner identity, never serialized
    std::string name;
    std::string source;
    std::vector<std::pair<uintptr_t, std::vector<uint8_t>>> restore;  // game bytes to put back
    std::vector<ScriptAllocation> allocs;                             // caves to release/retire after undo
    std::vector<std::string> notes;
    std::shared_ptr<ScriptPatchState> patchState; // durable stopped publication/undo state
};

// Shared by script, trainer and Disasm patch sources. Includes allocated pages,
// not just entry-site restores, so another owner cannot patch a soon-freed cave.
std::string patch_conflict(uintptr_t at, size_t size, const std::vector<ActiveScript>& busy);

// Assemble + apply the [ENABLE] section. On failure, rollback is attempted.
// If rollback or temporary-cave cleanup cannot complete, `out` retains state so the
// caller can report the failure and retry Disable instead of losing ownership.
// A nonempty owning `out` must be disabled before it can be reused.
// With `dry` = true no existing target bytes are patched: temporary caves are allocated so
// addresses are realistic, the script is fully assembled and validated, then the
// caves are released again. Use it for a "Check" button.
// `active` (optional) is the list of already-applied scripts. If the new script
// would patch bytes/pages another script owns, it is refused — otherwise
// disabling them out of order could leave a jump into freed memory.
bool asm_enable(Target& t, const std::string& src, const std::string& name,
                ActiveScript& out, AsmResult& res, bool dry = false,
                const std::vector<ActiveScript>* active = nullptr,
                std::atomic<bool>* cancel = nullptr, std::atomic<float>* progress = nullptr,
                bool expert = false);

// Restore original bytes (reverse order), then release unpublished caves or
// retire published caves into Target's exact-process lifetime journal. A failed
// restore retains remaining undo and all caves; return false and retry later.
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

// ── verified auto-detour ─────────────────────────────────────────────────────
// Copies the ORIGINAL instructions at `site` verbatim into a nearby cave and
// jumps back. The machine then executes exactly the instructions it would have,
// so flags and stack are preserved by construction. Only position-independent
// instructions are allowed: a RIP-relative operand or a relative branch/call
// would address something different from a new location, so the site is refused
// rather than mis-relocated.
//
// The entry patch is written with Target::write_code (threads stopped), the cave
// is an owned ExecAllocation, and revert restores the exact original bytes then
// retires the cave.
struct DetourResult {
    bool ok = false;
    uintptr_t cave = 0;
    uintptr_t site = 0;
    size_t total = 0;                    // bytes stolen at the site
    std::vector<uint8_t> original;       // exact bytes to restore
    std::vector<uint32_t> boundaries;    // safe parked-IP offsets inside original
    std::string error;
};

DetourResult install_detour(Target& t, uintptr_t site, size_t maxBytes = 24);

// Restore the original bytes (thread-stopped) then retire the cave. Refuses and
// leaves everything owned if the entry could not be restored.
bool revert_detour(Target& t, const DetourResult& detour, std::string* error = nullptr);

// ── replace instruction(s) with user code ────────────────────────────────────
// The real "trainer patch": the code at `site` (whole instructions, at least 5
// bytes) is replaced by `code` assembled at the cave, which then jumps back to
// the instruction after the replaced region. The replaced instructions are
// skipped, so the user's code takes their place (e.g. replace
// `mov [rcx+0x20], eax` with `mov dword ptr [rcx+0x20], 999`).
//
// Flag safety: if the replaced instructions do not modify the CPU flags, the
// user's code is automatically wrapped in pushfq/popfq, so the flags the game
// sees afterwards are exactly what they would have been. If the replaced
// instructions DO modify flags there is no way to reproduce that from user code,
// so safe mode refuses; `advanced` applies it anyway (the user takes the risk).
// Stack safety: safe mode refuses user code that unbalances the stack or writes
// RSP; `advanced` bypasses that too. Every apply still uses Target::write_code
// (threads stopped) and exact undo.
struct ReplaceResult {
    bool ok = false;
    uintptr_t cave = 0;
    uintptr_t site = 0;
    size_t total = 0;
    bool wrappedFlags = false;
    std::vector<uint8_t> original;
    std::vector<uint32_t> boundaries;
    std::string error;
};

ReplaceResult replace_instructions(Target& t, uintptr_t site, const std::string& asmText,
                                   bool advanced, size_t maxBytes = 24);

bool revert_replacement(Target& t, const ReplaceResult& result, std::string* error = nullptr);

// Encode a jump placed at `at` that reaches `to`. Returns a 5-byte `E9 rel32`
// when the target is within range, otherwise a 14-byte absolute
// `FF 25 00 00 00 00` + imm64 (`jmp qword ptr [rip+0]`, pointer follows the
// instruction). Pure, so the choice between them is unit-testable and cannot
// silently emit an unreachable rel32.
std::vector<uint8_t> encode_jump(uintptr_t at, uintptr_t to);

} // namespace hx
