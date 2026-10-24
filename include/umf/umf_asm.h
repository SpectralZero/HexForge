/*
 * umf_asm.h — a small, self-contained x86-64 instruction encoder.
 *
 * This is a dependency-free assembler for the practical subset of x64 that
 * game-trainer code caves / auto-assembler scripts use. It is compiled directly
 * into the runtime DLL, both tools, and the test harness. It is deliberately
 * plain C with no UMF_API / dllexport: each
 * target gets its own copy and no symbol has to cross the DLL boundary.
 *
 * Design choices that keep it correct and simple:
 *   - All relative branches (jmp/call/jcc) always encode as rel32 (fixed size),
 *     so an instruction's length never depends on a not-yet-known label. This
 *     lets a two-pass assembler assign addresses in one forward pass.
 *   - Numbers are decimal by default. Use a 0x prefix or a trailing 'h' for hex,
 *     or (float)N / (double)N for IEEE-754 immediates.
 *   - Unsupported forms fail with a clear message instead of emitting wrong bytes.
 *
 * Verified against Zydis (decode-the-encoding round trip) in tests/test_asm.c.
 */
#ifndef UMF_ASM_H
#define UMF_ASM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Encode a single assembly instruction.
 *
 *   line   : one instruction in Intel syntax, e.g. "mov [rbx+0x14], 1000".
 *            A leading/trailing blanks and a ';' or '//' comment are ignored.
 *            Labels, directives and multi-line scripts are NOT handled here —
 *            that belongs to the auto-assembler layer; this encodes one opcode.
 *   rip    : the virtual address the instruction will live at. Needed so that
 *            jmp/call/jcc <absolute-target> encode the correct rel32.
 *   out    : output buffer for the machine code.
 *   cap    : capacity of `out` in bytes.
 *   err    : optional buffer for an error message (may be NULL).
 *   errcap : capacity of `err`.
 *
 * Returns bytes written on success (an instruction is at most 15 bytes; data
 * directives may be longer), or 0 on error (with a
 * message in `err`, if provided). A blank line or comment-only line returns 0
 * with an empty error — callers that allow blank lines should check err[0].
 */
size_t umf_asm_encode(const char* line, uint64_t rip,
                      uint8_t* out, size_t cap,
                      char* err, size_t errcap);

/*
 * Build an absolute jump from `at` to `dest`.
 *   - If `dest` is within +-2GB of the end of a 5-byte instruction, emits the
 *     5-byte  E9 <rel32>  form and returns 5.
 *   - Otherwise emits the 14-byte  FF 25 00000000 <qword dest>  form (an
 *     indirect jump through an inline 64-bit pointer) and returns 14.
 * `out` must have room for at least 14 bytes. Returns bytes written.
 */
size_t umf_asm_make_jmp(uint64_t at, uint64_t dest, uint8_t* out, size_t cap);

/* Length in bytes of the jump umf_asm_make_jmp would emit (5 or 14). */
size_t umf_asm_jmp_len(uint64_t at, uint64_t dest);

#ifdef __cplusplus
}
#endif

#endif /* UMF_ASM_H */
