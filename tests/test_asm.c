/*
 * test_asm.c — verify the umf_asm x64 encoder by decoding its output with Zydis.
 *
 * For each line we assemble, we decode the bytes back with Zydis and check:
 *   - the decode consumes exactly the number of bytes we emitted (catches bad
 *     lengths / stray prefixes),
 *   - the decoded mnemonic is the one we asked for (catches wrong opcodes),
 *   - the formatted text contains an expected token (catches wrong REX/ModRM →
 *     wrong registers or operands).
 * A handful of cases also assert the exact byte sequence.
 */
#include "umf/umf_asm.h"
#include "test_framework.h"

#include <Zydis/Zydis.h>
#include <windows.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>

static void lower_into(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    for (; src[i] && i + 1 < cap; i++) dst[i] = (char)tolower((unsigned char)src[i]);
    dst[i] = 0;
}

/* encode + Zydis round-trip. Returns 1 if mnemonic/length/substr all match. */
static int rt(const char* line, uint64_t rip, const char* mnem, const char* substr) {
    uint8_t out[32]; char err[160];
    size_t n = umf_asm_encode(line, rip, out, sizeof(out), err, sizeof(err));
    if (!n) { printf("    [enc fail] \"%s\": %s\n", line, err); return 0; }

    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisDecodedInstruction ins;
    ZydisDecodedOperand dops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, out, n, &ins, dops))) {
        printf("    [dec fail] \"%s\" (%zu bytes)\n", line, n); return 0;
    }
    if (ins.length != n) {
        printf("    [len %u != %zu] \"%s\"\n", ins.length, n, line); return 0;
    }
    const char* dm = ZydisMnemonicGetString(ins.mnemonic);
    if (mnem && _stricmp(dm, mnem) != 0) {
        printf("    [mnem %s != %s] \"%s\"\n", dm, mnem, line); return 0;
    }
    if (substr) {
        ZydisFormatter fmt;
        ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
        char text[160];
        ZydisFormatterFormatInstruction(&fmt, &ins, dops, ins.operand_count_visible,
                                        text, sizeof(text), rip, ZYAN_NULL);
        char lt[160], ls[80];
        lower_into(lt, sizeof(lt), text);
        lower_into(ls, sizeof(ls), substr);
        if (!strstr(lt, ls)) {
            printf("    [substr '%s' not in '%s'] \"%s\"\n", substr, text, line); return 0;
        }
    }
    return 1;
}

/* exact-byte assertion */
static int bytes_eq(const char* line, uint64_t rip, const uint8_t* exp, size_t ne) {
    uint8_t out[32]; char err[160];
    size_t n = umf_asm_encode(line, rip, out, sizeof(out), err, sizeof(err));
    if (n != ne || memcmp(out, exp, ne) != 0) {
        printf("    [bytes] \"%s\" got", line);
        for (size_t i = 0; i < n; i++) printf(" %02X", out[i]);
        printf(" want");
        for (size_t i = 0; i < ne; i++) printf(" %02X", exp[i]);
        printf("\n");
        return 0;
    }
    return 1;
}

static int rejects(const char* line, uint64_t rip) {
    uint8_t out[32];
    char err[160];
    return umf_asm_encode(line, rip, out, sizeof(out), err, sizeof(err)) == 0 && err[0] != 0;
}

void run_asm_tests(void) {
    const uint64_t R = 0x140001000ULL;   /* a plausible .text rip */

    /* ── exact bytes (the encodings a trainer relies on most) ── */
    CHECK(bytes_eq("nop", R, (const uint8_t[]){0x90}, 1), "nop = 90");
    CHECK(bytes_eq("ret", R, (const uint8_t[]){0xC3}, 1), "ret = C3");
    CHECK(bytes_eq("int3", R, (const uint8_t[]){0xCC}, 1), "int3 = CC");
    CHECK(bytes_eq("mov eax, 1", R, (const uint8_t[]){0xB8,0x01,0x00,0x00,0x00}, 5), "mov eax,1 = B8 01000000");
    CHECK(bytes_eq("mov rax, 1", R, (const uint8_t[]){0x48,0xC7,0xC0,0x01,0x00,0x00,0x00}, 7), "mov rax,1 = 48 C7 C0 ..");
    CHECK(bytes_eq("mov [rbx+0x14], eax", R, (const uint8_t[]){0x89,0x43,0x14}, 3), "mov [rbx+14],eax = 89 43 14");
    CHECK(bytes_eq("mov dword ptr [rbx+0x14], 1000", R, (const uint8_t[]){0xC7,0x43,0x14,0xE8,0x03,0x00,0x00}, 7), "mov dword[rbx+14],1000");
    CHECK(bytes_eq("sub rsp, 0x28", R, (const uint8_t[]){0x48,0x83,0xEC,0x28}, 4), "sub rsp,28 = 48 83 EC 28");
    CHECK(bytes_eq("add eax, ebx", R, (const uint8_t[]){0x03,0xC3}, 2), "add eax,ebx = 03 C3");
    CHECK(bytes_eq("push rax", R, (const uint8_t[]){0x50}, 1), "push rax = 50");
    CHECK(bytes_eq("push r8", R, (const uint8_t[]){0x41,0x50}, 2), "push r8 = 41 50");
    CHECK(bytes_eq("pop rbx", R, (const uint8_t[]){0x5B}, 1), "pop rbx = 5B");

    /* jmp at R to R-5 => E9 with rel -10 (0xFFFFFFF6) is fiddly; use self+5 */
    CHECK(bytes_eq("jmp 0x140001000", R, (const uint8_t[]){0xE9,0xFB,0xFF,0xFF,0xFF}, 5), "jmp self = E9 FB FF FF FF");

    /* movabs for a full 64-bit immediate */
    CHECK(bytes_eq("mov rax, 0x123456789A", R,
                   (const uint8_t[]){0x48,0xB8,0x9A,0x78,0x56,0x34,0x12,0x00,0x00,0x00}, 10),
          "mov rax,imm64 = movabs");

    /* data directives (hex by default) */
    CHECK(bytes_eq("db 90", R, (const uint8_t[]){0x90}, 1), "db 90 = 90");
    CHECK(bytes_eq("db 0x90, 0x90, 90", R, (const uint8_t[]){0x90,0x90,0x90}, 3), "db list");
    CHECK(bytes_eq("db 29 41 40", R, (const uint8_t[]){0x29,0x41,0x40}, 3), "db space-separated (data/AOB style)");
    CHECK(bytes_eq("dd 0x11223344", R, (const uint8_t[]){0x44,0x33,0x22,0x11}, 4), "dd little-endian");
    CHECK(bytes_eq("dq 0x1122334455667788", R,
                   (const uint8_t[]){0x88,0x77,0x66,0x55,0x44,0x33,0x22,0x11}, 8), "dq little-endian");

    /* ── Zydis round-trip (broad coverage) ── */
    CHECK(rt("leave", R, "leave", NULL), "leave");
    CHECK(rt("cqo", R, "cqo", NULL), "cqo");
    CHECK(rt("pushfq", R, "pushfq", NULL), "pushfq");
    CHECK(rt("popfq", R, "popfq", NULL), "popfq");

    CHECK(rt("mov al, 5", R, "mov", "al"), "mov al,imm");
    CHECK(rt("mov r8d, 7", R, "mov", "r8d"), "mov r8d,imm");
    CHECK(rt("mov rcx, -1", R, "mov", "rcx"), "mov rcx,-1 (sign-ext)");
    CHECK(rt("mov ebx, 0xFFFFFFFF", R, "mov", "ebx"), "mov ebx,0xFFFFFFFF");
    CHECK(rt("mov eax, ebx", R, "mov", "ebx"), "mov eax,ebx");
    CHECK(rt("mov rax, rcx", R, "mov", "rcx"), "mov rax,rcx");
    CHECK(rt("mov r8, r9", R, "mov", "r9"), "mov r8,r9");
    CHECK(rt("mov al, bl", R, "mov", "bl"), "mov al,bl");

    CHECK(rt("mov eax, [rbx]", R, "mov", "[rbx]"), "mov eax,[rbx]");
    CHECK(rt("mov eax, [rbx+0x10]", R, "mov", "rbx"), "mov eax,[rbx+10]");
    CHECK(rt("mov rax, [rbx+rcx*4+0x8]", R, "mov", "rcx*4"), "mov rax,[rbx+rcx*4+8]");
    CHECK(rt("mov [rax], rbx", R, "mov", "[rax]"), "mov [rax],rbx");
    CHECK(rt("mov [rsp+0x20], rax", R, "mov", "rsp"), "mov [rsp+20],rax (SIB)");
    CHECK(rt("mov qword ptr [r12], rax", R, "mov", "r12"), "mov [r12],rax (SIB r12)");
    CHECK(rt("mov rax, [rbp+0x8]", R, "mov", "rbp"), "mov rax,[rbp+8]");
    CHECK(rt("mov byte ptr [rax], 1", R, "mov", "byte"), "mov byte[rax],1");
    CHECK(rt("mov qword ptr [rax], 5", R, "mov", "qword"), "mov qword[rax],5");
    CHECK(rt("mov dword ptr [rcx], (float)100", R, "mov", "dword"), "mov dword[rcx],(float)");

    CHECK(rt("add rax, 0x100", R, "add", "rax"), "add rax,0x100");
    CHECK(rt("sub dword ptr [rbx+0x14], eax", R, "sub", "eax"), "sub [rbx+14],eax");
    CHECK(rt("and rax, 0xF", R, "and", "rax"), "and rax,0xF");
    CHECK(rt("or r8, r9", R, "or", "r9"), "or r8,r9");
    CHECK(rt("cmp dword ptr [rbx], 10", R, "cmp", "dword"), "cmp dword[rbx],10");
    CHECK(rt("xor eax, eax", R, "xor", "eax"), "xor eax,eax");
    CHECK(rt("add rsp, 0x28", R, "add", "rsp"), "add rsp,28");

    CHECK(rt("inc eax", R, "inc", "eax"), "inc eax");
    CHECK(rt("dec rcx", R, "dec", "rcx"), "dec rcx");
    CHECK(rt("inc dword ptr [rbx]", R, "inc", "[rbx]"), "inc dword[rbx]");
    CHECK(rt("neg rax", R, "neg", "rax"), "neg rax");
    CHECK(rt("not eax", R, "not", "eax"), "not eax");

    CHECK(rt("lea rax, [rbx+0x10]", R, "lea", "rbx"), "lea rax,[rbx+10]");
    CHECK(rt("lea rcx, [rax+rbx*2+0x4]", R, "lea", "rbx*2"), "lea rcx,[rax+rbx*2+4]");

    CHECK(rt("test eax, eax", R, "test", "eax"), "test eax,eax");
    CHECK(rt("test rax, rax", R, "test", "rax"), "test rax,rax");
    CHECK(rt("test dword ptr [rbx], 1", R, "test", "dword"), "test dword[rbx],1");

    CHECK(rt("push 0x10", R, "push", NULL), "push imm");
    CHECK(rt("call 0x140002000", R, "call", "140002000"), "call rel32");
    CHECK(rt("je 0x140001050", R, "jz", "140001050"), "je rel32");
    CHECK(rt("jne 0x140000900", R, "jnz", "140000900"), "jne rel32 (backward)");
    CHECK(rt("jg 0x140001100", R, "jnle", "140001100"), "jg rel32");
    CHECK(rt("jmp rax", R, "jmp", "rax"), "jmp rax");
    CHECK(rt("jmp [rax]", R, "jmp", "[rax]"), "jmp [rax]");
    CHECK(rt("call rax", R, "call", "rax"), "call rax");

    CHECK(rt("movzx eax, byte ptr [rbx]", R, "movzx", "byte"), "movzx eax,byte[rbx]");
    CHECK(rt("movzx eax, al", R, "movzx", "al"), "movzx eax,al");
    CHECK(rt("movsx rax, byte ptr [rcx]", R, "movsx", "byte"), "movsx rax,byte[rcx]");
    CHECK(rt("movsxd rax, dword ptr [rbx]", R, "movsxd", "dword"), "movsxd rax,dword[rbx]");
    CHECK(rt("movsxd rax, ecx", R, "movsxd", "ecx"), "movsxd rax,ecx");

    CHECK(rt("movss xmm0, [rbx]", R, "movss", "xmm0"), "movss xmm0,[rbx]");
    CHECK(rt("movss [rbx], xmm1", R, "movss", "xmm1"), "movss [rbx],xmm1");
    CHECK(rt("movsd xmm0, xmm1", R, "movsd", "xmm1"), "movsd xmm0,xmm1");
    CHECK(rt("addss xmm0, xmm1", R, "addss", "xmm1"), "addss xmm0,xmm1");
    CHECK(rt("subss xmm0, [rax]", R, "subss", "xmm0"), "subss xmm0,[rax]");
    CHECK(rt("mulsd xmm2, xmm3", R, "mulsd", "xmm3"), "mulsd xmm2,xmm3");
    CHECK(rt("movaps xmm0, [rax]", R, "movaps", "xmm0"), "movaps xmm0,[rax]");
    CHECK(rt("comiss xmm0, xmm1", R, "comiss", "xmm1"), "comiss xmm0,xmm1");

    /* ADR-036: bswap + scalar int <-> float/double conversions */
    CHECK(bytes_eq("bswap eax", R, (const uint8_t[]){0x0F, 0xC8}, 2) &&
          rt("bswap eax", R, "bswap", "eax"), "bswap eax exact bytes + Zydis round-trip");
    CHECK(bytes_eq("bswap r9", R, (const uint8_t[]){0x49, 0x0F, 0xC9}, 3) &&
          rt("bswap r9", R, "bswap", "r9"), "bswap r9 exact bytes + Zydis round-trip");
    CHECK(rejects("bswap ax", R) && rejects("bswap al", R), "bswap rejects 16-bit and 8-bit registers");
    CHECK(bytes_eq("cvtsi2ss xmm0, eax", R, (const uint8_t[]){0xF3, 0x0F, 0x2A, 0xC0}, 4) &&
          rt("cvtsi2ss xmm0, eax", R, "cvtsi2ss", "eax"), "cvtsi2ss xmm0, eax exact bytes + round-trip");
    CHECK(bytes_eq("cvtsi2sd xmm1, rax", R, (const uint8_t[]){0xF2, 0x48, 0x0F, 0x2A, 0xC8}, 5) &&
          rt("cvtsi2sd xmm1, rax", R, "cvtsi2sd", "rax"), "cvtsi2sd xmm1, rax exact bytes + round-trip");
    CHECK(bytes_eq("cvttss2si eax, xmm0", R, (const uint8_t[]){0xF3, 0x0F, 0x2C, 0xC0}, 4) &&
          rt("cvttss2si eax, xmm0", R, "cvttss2si", "xmm0"), "cvttss2si eax, xmm0 exact bytes + round-trip");
    CHECK(bytes_eq("cvttsd2si rcx, xmm2", R, (const uint8_t[]){0xF2, 0x48, 0x0F, 0x2C, 0xCA}, 5) &&
          rt("cvttsd2si rcx, xmm2", R, "cvttsd2si", "xmm2"), "cvttsd2si rcx, xmm2 exact bytes + round-trip");

    /* r8-r15 memory base/index exercise REX.B / REX.X */
    CHECK(rt("mov eax, [r8+0x10]", R, "mov", "r8"), "mov eax,[r8+10] (REX.B)");
    CHECK(rt("mov eax, [rax+r9*2]", R, "mov", "r9*2"), "mov eax,[rax+r9*2] (REX.X)");

    CHECK(rejects("mov eax, [0x100000000]", R), "oversized absolute address cannot return an incomplete opcode");
    CHECK(rejects("mov dword ptr [rax+0x100000000], 1", R), "failed memory encoding cannot append an immediate and succeed");
    CHECK(rejects("mov eax, [rcx*4+0x100000000]", R), "index-only displacement must fit disp32");
    CHECK(rejects("mov ah, [r8]", R), "AH destination plus REX-required memory is refused");
    CHECK(rejects("mov [r8], ah", R), "AH source plus REX-required memory is refused");
    CHECK(rejects("add ah, [r8]", R), "ALU high-byte register plus REX is refused");
    CHECK(rejects("test spl, ah", R), "mixed high-byte and REX-only byte registers are refused");
    CHECK(rt("mov ah, [rax]", R, "mov", "ah"), "AH still works without REX");
    CHECK(rt("movzx eax, spl", R, "movzx", "spl"), "REX-only byte source is encoded as SPL, not AH");
    CHECK(rt("test al, spl", R, "test", "spl"), "REX-only byte register-field operand is encoded correctly");
    CHECK(rejects("jmp 0x240001005", R), "far JMP cannot silently truncate its rel32");
    CHECK(rejects("call 0x240001005", R), "far CALL cannot silently truncate its rel32");
    CHECK(rejects("je 0x240001006", R), "far conditional branch cannot silently truncate its rel32");
    CHECK(rejects("jmp 0x1000", 0xFFFFFFFFFFFFFFFEULL), "branch instruction-end overflow is refused");
    CHECK(bytes_eq("jmp 0x1C0001004", R, (const uint8_t[]){0xE9,0xFF,0xFF,0xFF,0x7F}, 5),
          "positive rel32 boundary is accepted");
    CHECK(bytes_eq("jmp 0xC0001005", R, (const uint8_t[]){0xE9,0x00,0x00,0x00,0x80}, 5),
          "negative rel32 boundary is accepted");
    CHECK(rejects("mov xmm0, 1", R), "unsupported XMM immediate form cannot encode as a GPR move");
    CHECK(rejects("imul eax, 5", R), "unsupported immediate-as-rm operand is refused");

    CHECK(rejects("mov rax, 18446744073709551616", R), "decimal immediate overflow is refused");
    CHECK(rejects("mov rax, 0x10000000000000000", R), "hex immediate overflow is refused");
    CHECK(rejects("mov rax, -9223372036854775809", R), "negative immediate overflow is refused");
    CHECK(rejects("dq 10000000000000000", R), "data integer overflow is refused");
    CHECK(rejects("mov eax, [rax+0x7FFFFFFFFFFFFFFF+1]", R), "displacement addition cannot overflow");
    CHECK(rejects("mov eax, [rax-0x8000000000000000]", R), "displacement negation cannot overflow");
    CHECK(rejects("mov eax, [rax]junk", R), "memory operand cannot discard trailing text");
    CHECK(rejects("mov eax, 1,", R), "trailing empty operand is refused");
    CHECK(rejects("mov eax,,1", R), "interior empty operand is refused");
    CHECK(rejects("mov eax, [rcx+]", R), "trailing memory operator is refused");
    CHECK(rejects("mov eax, [rcx-rdx]", R), "unencodable register subtraction is refused");
    CHECK(bytes_eq("mov eax, [rcx--0x10]", R, (const uint8_t[]){0x8B,0x41,0x10}, 3),
          "double minus in a memory displacement preserves its positive sign");
    CHECK(bytes_eq("mov eax, [rcx+-0x10]", R, (const uint8_t[]){0x8B,0x41,0xF0}, 3),
          "unary negative memory displacement preserves its negative sign");
    CHECK(rt("mov rax, -9223372036854775808", R, "mov", "rax"), "INT64_MIN still round-trips");
    CHECK(bytes_eq("dq FFFFFFFFFFFFFFFF", R,
                   (const uint8_t[]){0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF}, 8),
          "full unsigned qword bit patterns remain valid");
    {
        char line[640];
        memset(line, ' ', sizeof(line));
        memcpy(line, "mov eax, 1", 10);
        memcpy(line + 620, "junk", 4);
        line[639] = 0;
        CHECK(rejects(line, R), "overlong instruction cannot assemble its valid prefix");

        memset(line, ' ', sizeof(line));
        memcpy(line, "mov eax, 1", 10);
        memcpy(line + 230, "junk", 4);
        line[234] = 0;
        CHECK(rejects(line, R), "overlong operand cannot assemble its valid prefix");

        memcpy(line, "db ", 3);
        memset(line + 3, '0', 128);
        memcpy(line + 131, "junk", 5);
        CHECK(rejects(line, R), "overlong data token cannot assemble its valid prefix");

        memcpy(line, "db ", 3);
        memset(line + 3, '0', 126);
        line[129] = '1'; line[130] = 0;
        CHECK(bytes_eq(line, R, (const uint8_t[]){1}, 1), "exact data-token boundary is accepted");

        memset(line, ' ', sizeof(line));
        memcpy(line, "nop", 3); line[511] = 0;
        CHECK(rt(line, R, "nop", NULL), "exact instruction-line boundary is accepted");
        line[511] = ' '; line[512] = 0;
        CHECK(rejects(line, R), "instruction-line boundary plus one is refused");

        memcpy(line, "nop //", 6);
        memset(line + 6, 'x', sizeof(line) - 7); line[639] = 0;
        CHECK(rt(line, R, "nop", NULL), "long comments are stripped without truncating code");
    }

    /* ── shifts / rotates ── */
    CHECK(bytes_eq("shl eax, 3", R, (const uint8_t[]){0xC1,0xE0,0x03}, 3), "shl eax,3 = C1 E0 03");
    CHECK(bytes_eq("shl eax, 1", R, (const uint8_t[]){0xD1,0xE0}, 2), "shl eax,1 uses the short form");
    CHECK(bytes_eq("shr rax, 4", R, (const uint8_t[]){0x48,0xC1,0xE8,0x04}, 4), "shr rax,4 = 48 C1 E8 04");
    CHECK(rt("sar eax, 2", R, "sar", "eax"), "sar eax,2");
    CHECK(rt("shl rdx, cl", R, "shl", "cl"), "shl rdx,cl (variable count)");
    CHECK(rt("rol eax, 8", R, "rol", "eax"), "rol eax,8");
    CHECK(rt("ror r8d, 1", R, "ror", "r8d"), "ror r8d,1");
    CHECK(rt("shl dword ptr [rbx], 2", R, "shl", "[rbx]"), "shl dword[rbx],2");

    /* ── imul / mul / div / idiv ── */
    CHECK(rt("imul eax, ebx", R, "imul", "ebx"), "imul eax,ebx (2-operand)");
    CHECK(rt("imul rax, rcx", R, "imul", "rcx"), "imul rax,rcx");
    CHECK(rt("imul eax, ebx, 10", R, "imul", "ebx"), "imul eax,ebx,10 (3-operand imm8)");
    CHECK(rt("imul eax, ebx, 1000", R, "imul", "ebx"), "imul eax,ebx,1000 (3-operand imm32)");
    CHECK(rt("imul dword ptr [rbx]", R, "imul", "[rbx]"), "imul dword[rbx] (1-operand)");
    CHECK(rt("mul ecx", R, "mul", "ecx"), "mul ecx");
    CHECK(rt("div ecx", R, "div", "ecx"), "div ecx");
    CHECK(rt("idiv ecx", R, "idiv", "ecx"), "idiv ecx");
    CHECK(rt("idiv rcx", R, "idiv", "rcx"), "idiv rcx");

    /* ── cmovcc ── */
    CHECK(rt("cmove eax, ebx", R, "cmovz", "ebx"), "cmove eax,ebx");
    CHECK(rt("cmovne rax, rcx", R, "cmovnz", "rcx"), "cmovne rax,rcx");
    CHECK(rt("cmovg eax, dword ptr [rbx]", R, "cmovnle", "[rbx]"), "cmovg eax,dword[rbx]");
    CHECK(rt("cmovl eax, ebx", R, "cmovl", "ebx"), "cmovl eax,ebx");

    /* ── jmpabs: 14-byte absolute jump ── */
    CHECK(bytes_eq("jmpabs 0x7FF912345678", R,
                   (const uint8_t[]){0xFF,0x25,0x00,0x00,0x00,0x00,
                                     0x78,0x56,0x34,0x12,0xF9,0x7F,0x00,0x00}, 14),
          "jmpabs = FF 25 + embedded qword");

    /* ── pushad/popad building blocks (the macro expands to these) ── */
    CHECK(rt("movups [rsp], xmm0", R, "movups", "rsp"), "movups [rsp],xmm0 (pushad)");
    CHECK(rt("movups xmm5, [rsp+0x50]", R, "movups", "xmm5"), "movups xmm5,[rsp+50] (popad)");
    CHECK(bytes_eq("sub rsp, 0x60", R, (const uint8_t[]){0x48,0x83,0xEC,0x60}, 4), "sub rsp,60 (pushad)");

    /* a clear error is reported, not wrong bytes */
    {
        uint8_t out[16]; char err[160];
        size_t n = umf_asm_encode("frobnicate rax, rbx", R, out, sizeof(out), err, sizeof(err));
        CHECK(n == 0 && err[0] != 0, "unknown mnemonic reports an error");
    }

    /* ── absolute jump builder ── */
    {
        uint8_t j[16];
        size_t n = umf_asm_make_jmp(0x140001000ULL, 0x140002000ULL, j, sizeof(j));
        CHECK(n == 5 && j[0] == 0xE9, "make_jmp near = 5-byte E9");
        int32_t rel = 0; memcpy(&rel, j + 1, 4);
        CHECK(rel == (int32_t)(0x140002000ULL - (0x140001000ULL + 5)), "make_jmp rel32 is correct");

        size_t nf = umf_asm_make_jmp(0x140001000ULL, 0x7FF900000000ULL, j, sizeof(j));
        CHECK(nf == 14 && j[0] == 0xFF && j[1] == 0x25, "make_jmp far = 14-byte FF/25");
        uint64_t dq = 0; memcpy(&dq, j + 6, 8);
        CHECK(dq == 0x7FF900000000ULL, "make_jmp far embeds the 64-bit target");
        CHECK(umf_asm_jmp_len(0x140001000ULL, 0x140002000ULL) == 5 &&
              umf_asm_jmp_len(0x140001000ULL, 0x7FF900000000ULL) == 14, "jmp_len matches make_jmp");
    }

    /* ── execution tests: the ultimate check that the bytes are real code ──
     * Assemble into RWX memory and actually call it. If any REX/ModRM/opcode
     * detail were wrong, these would return the wrong value or crash. */
    {
        uint8_t* page = (uint8_t*)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE,
                                               PAGE_EXECUTE_READWRITE);
        CHECK(page != NULL, "allocated an RWX page for execution tests");
        if (page) {
            char err[160];
            size_t at;

            /* int f(void) { return 1234; } */
            at = 0;
            at += umf_asm_encode("mov eax, 1234", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                int (*fn)(void) = (int (*)(void))page;
                CHECK(at > 0 && fn() == 1234, "executes: mov eax,1234 + ret returns 1234");
            }

            /* long long add(long long rcx, long long rdx) { return rcx + rdx; } */
            uint8_t* f2 = page + 64;
            at = 0;
            at += umf_asm_encode("mov rax, rcx", (uint64_t)(f2 + at), f2 + at, 32, err, sizeof(err));
            at += umf_asm_encode("add rax, rdx", (uint64_t)(f2 + at), f2 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(f2 + at), f2 + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long, long long) = (long long (*)(long long, long long))f2;
                CHECK(fn(7, 35) == 42, "executes: mov rax,rcx + add rax,rdx returns 42");
            }

            /* int load(void* rcx) { return *(int*)((char*)rcx + 8); } */
            uint8_t* f3 = page + 128;
            at = 0;
            at += umf_asm_encode("mov eax, [rcx+8]", (uint64_t)(f3 + at), f3 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(f3 + at), f3 + at, 32, err, sizeof(err));
            {
                int buf[4] = { 0, 0, 0xABCD, 0 };   /* +8 bytes = index 2 */
                int (*fn)(void*) = (int (*)(void*))f3;
                CHECK(fn(buf) == 0xABCD, "executes: mov eax,[rcx+8] reads the right offset");
            }

            /* store: void st(int* rcx) { *(int*)(rcx+0x14) = 999; } via mem,imm */
            uint8_t* f4 = page + 192;
            at = 0;
            at += umf_asm_encode("mov dword ptr [rcx+14], 999", (uint64_t)(f4 + at), f4 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(f4 + at), f4 + at, 32, err, sizeof(err));
            {
                uint8_t blob[64] = { 0 };
                void (*fn)(void*) = (void (*)(void*))f4;
                fn(blob);
                int got = 0; memcpy(&got, blob + 0x14, 4);
                CHECK(got == 999, "executes: mov dword[rcx+14],999 writes the right slot");
            }

            /* a taken forward jmp must skip an int3 */
            uint8_t* f5 = page + 256;
            at = 0;
            {
                char line[64];
                /* jmp over the int3 at f5+5 to the mov at f5+6 */
                snprintf(line, sizeof(line), "jmp 0x%llX", (unsigned long long)(uintptr_t)(f5 + 6));
                at += umf_asm_encode(line, (uint64_t)(f5 + at), f5 + at, 32, err, sizeof(err));
                f5[at++] = 0xCC;                      /* int3 - must be skipped */
                at += umf_asm_encode("mov eax, 7", (uint64_t)(f5 + at), f5 + at, 32, err, sizeof(err));
                at += umf_asm_encode("ret", (uint64_t)(f5 + at), f5 + at, 32, err, sizeof(err));
                int (*fn)(void)  = (int (*)(void))f5;
                CHECK(fn() == 7, "executes: jmp rel32 skips the int3 and returns 7");
            }

            /* make_jmp detour: f6 jumps to f7 which returns 55 */
            uint8_t* f6 = page + 512;
            uint8_t* f7 = page + 640;
            {
                size_t k = 0;
                k += umf_asm_encode("mov eax, 11", (uint64_t)(f7 + k), f7 + k, 32, err, sizeof(err));
                k += umf_asm_encode("add eax, 44", (uint64_t)(f7 + k), f7 + k, 32, err, sizeof(err));
                k += umf_asm_encode("ret", (uint64_t)(f7 + k), f7 + k, 32, err, sizeof(err));
                size_t jn = umf_asm_make_jmp((uint64_t)f6, (uint64_t)f7, f6, 16);
                int (*fn)(void) = (int (*)(void))f6;
                CHECK(jn == 5 && fn() == 55, "executes: make_jmp detour reaches the target (11+44)");
            }

            /* float path: movss load/store round-trips a float through xmm */
            uint8_t* f8 = page + 768;
            at = 0;
            at += umf_asm_encode("movss xmm0, [rcx]", (uint64_t)(f8 + at), f8 + at, 32, err, sizeof(err));
            at += umf_asm_encode("movss [rdx], xmm0", (uint64_t)(f8 + at), f8 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(f8 + at), f8 + at, 32, err, sizeof(err));
            {
                float src = 123.5f, dst = 0.0f;
                void (*fn)(void*, void*) = (void (*)(void*, void*))f8;
                fn(&src, &dst);
                CHECK(dst == 123.5f, "executes: movss load+store moves the float");
            }

            /* shift: (rcx << 3) + 1 */
            uint8_t* f9 = page + 896;
            at = 0;
            at += umf_asm_encode("mov rax, rcx", (uint64_t)(f9 + at), f9 + at, 32, err, sizeof(err));
            at += umf_asm_encode("shl rax, 3",   (uint64_t)(f9 + at), f9 + at, 32, err, sizeof(err));
            at += umf_asm_encode("add rax, 1",   (uint64_t)(f9 + at), f9 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret",          (uint64_t)(f9 + at), f9 + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))f9;
                CHECK(fn(5) == 41, "executes: shl rax,3 + add => 5*8+1 = 41");
            }

            /* imul: rcx * 7 via the 3-operand form */
            uint8_t* f10 = page + 1024;
            at = 0;
            at += umf_asm_encode("imul rax, rcx, 7", (uint64_t)(f10 + at), f10 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret",              (uint64_t)(f10 + at), f10 + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))f10;
                CHECK(fn(6) == 42, "executes: imul rax,rcx,7 => 6*7 = 42");
            }

            /* shr + imul 2-operand: (rcx >> 1) * rdx */
            uint8_t* f11 = page + 1152;
            at = 0;
            at += umf_asm_encode("mov rax, rcx",  (uint64_t)(f11 + at), f11 + at, 32, err, sizeof(err));
            at += umf_asm_encode("shr rax, 1",    (uint64_t)(f11 + at), f11 + at, 32, err, sizeof(err));
            at += umf_asm_encode("imul rax, rdx", (uint64_t)(f11 + at), f11 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret",           (uint64_t)(f11 + at), f11 + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long, long long) = (long long (*)(long long, long long))f11;
                CHECK(fn(20, 4) == 40, "executes: (20>>1)*4 = 40");
            }

            /* cmov: return rcx > rdx ? rcx : rdx  (max) */
            uint8_t* f12 = page + 1280;
            at = 0;
            at += umf_asm_encode("mov rax, rdx",   (uint64_t)(f12 + at), f12 + at, 32, err, sizeof(err));
            at += umf_asm_encode("cmp rcx, rdx",   (uint64_t)(f12 + at), f12 + at, 32, err, sizeof(err));
            at += umf_asm_encode("cmovg rax, rcx", (uint64_t)(f12 + at), f12 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret",            (uint64_t)(f12 + at), f12 + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long, long long) = (long long (*)(long long, long long))f12;
                CHECK(fn(9, 4) == 9 && fn(2, 7) == 7, "executes: cmovg picks the larger operand");
            }

            /* idiv: rcx / rdx (signed). cqo sign-extends rax into RDX:RAX, so the
             * divisor has to be moved out of rdx first - that is the real
             * calling sequence, and getting it wrong divides by zero. */
            uint8_t* f13 = page + 1408;
            at = 0;
            at += umf_asm_encode("mov rax, rcx", (uint64_t)(f13 + at), f13 + at, 32, err, sizeof(err));
            at += umf_asm_encode("mov r8, rdx",  (uint64_t)(f13 + at), f13 + at, 32, err, sizeof(err));
            at += umf_asm_encode("cqo",          (uint64_t)(f13 + at), f13 + at, 32, err, sizeof(err));
            at += umf_asm_encode("idiv r8",      (uint64_t)(f13 + at), f13 + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret",          (uint64_t)(f13 + at), f13 + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long, long long) = (long long (*)(long long, long long))f13;
                CHECK(fn(84, 2) == 42 && fn(-90, 3) == -30, "executes: cqo + idiv divides correctly");
            }

            /* pushad/popad body must preserve every volatile register it saves.
             * Save, clobber, restore, then return the register we clobbered. */
            uint8_t* f14 = page + 1536;
            at = 0;
            {
                static const char* save[] = {
                    "push rax","push rcx","push rdx","push r8","push r9","push r10","push r11",
                    "pushfq","sub rsp, 0x60",
                    "movups [rsp], xmm0","movups [rsp+0x10], xmm1","movups [rsp+0x20], xmm2",
                    "movups [rsp+0x30], xmm3","movups [rsp+0x40], xmm4","movups [rsp+0x50], xmm5",
                };
                static const char* restore[] = {
                    "movups xmm5, [rsp+0x50]","movups xmm4, [rsp+0x40]","movups xmm3, [rsp+0x30]",
                    "movups xmm2, [rsp+0x20]","movups xmm1, [rsp+0x10]","movups xmm0, [rsp]",
                    "add rsp, 0x60","popfq",
                    "pop r11","pop r10","pop r9","pop r8","pop rdx","pop rcx","pop rax",
                };
                int ok = 1;
                for (size_t k = 0; k < sizeof(save) / sizeof(save[0]); k++) {
                    size_t n = umf_asm_encode(save[k], (uint64_t)(f14 + at), f14 + at, 32, err, sizeof(err));
                    if (!n) { ok = 0; printf("    [pushad] %s: %s\n", save[k], err); break; }
                    at += n;
                }
                /* clobber the saved registers */
                at += umf_asm_encode("mov rcx, 0x1234", (uint64_t)(f14 + at), f14 + at, 32, err, sizeof(err));
                at += umf_asm_encode("mov r11, 0x5678", (uint64_t)(f14 + at), f14 + at, 32, err, sizeof(err));
                for (size_t k = 0; k < sizeof(restore) / sizeof(restore[0]); k++) {
                    size_t n = umf_asm_encode(restore[k], (uint64_t)(f14 + at), f14 + at, 32, err, sizeof(err));
                    if (!n) { ok = 0; printf("    [popad] %s: %s\n", restore[k], err); break; }
                    at += n;
                }
                /* rcx must be back to its incoming value */
                at += umf_asm_encode("mov rax, rcx", (uint64_t)(f14 + at), f14 + at, 32, err, sizeof(err));
                at += umf_asm_encode("ret",          (uint64_t)(f14 + at), f14 + at, 32, err, sizeof(err));
                long long (*fn)(long long) = (long long (*)(long long))f14;
                CHECK(ok, "pushad/popad expansion all encodes");
                CHECK(ok && fn(0xABCDEF) == 0xABCDEF,
                      "executes: pushad/popad restores a clobbered register");
            }

            uint8_t* f15 = page + 2048;
            size_t n = umf_asm_encode("mov rax, -9223372036854775808", (uint64_t)f15, f15, 32, err, sizeof(err));
            size_t ret = umf_asm_encode("ret", (uint64_t)(f15 + n), f15 + n, 32, err, sizeof(err));
            CHECK(n == 10 && ret == 1 && ((int64_t (*)(void))f15)() == INT64_MIN,
                  "executes: exact negative int64 boundary survives parsing");

            /* Widened ISA forms, executed. Each function is assembled from the
             * new mnemonics and called; a wrong opcode or ModRM would return a
             * wrong value or fault, which the decode test alone cannot catch. */

            /* adc: long long adc3(long long rcx) { adc rcx, 3; mov rax, rcx; ret } */
            at = 0;
            at += umf_asm_encode("adc rcx, 3", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("mov rax, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))page;
                /* CF is undefined on entry; with CF=0 adc adds 3 exactly. */
                CHECK(at > 0 && fn(10) == 13 && fn(-1) == 2,
                      "executes: adc rcx,3 adds the immediate");
            }

            /* sbb: long long sbb3(long long rcx) { sbb rcx, 3; mov rax, rcx; ret } */
            at = 0;
            at += umf_asm_encode("sbb rcx, 3", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("mov rax, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))page;
                CHECK(at > 0 && fn(10) == 7 && fn(0) == -3,
                      "executes: sbb rcx,3 subtracts the immediate");
            }

            /* setcc: int iszero(long long rcx) { test rcx,rcx; sete al; movzx eax,al; ret } */
            at = 0;
            at += umf_asm_encode("test rcx, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("sete al", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("movzx eax, al", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                int (*fn)(long long) = (int (*)(long long))page;
                CHECK(at > 0 && fn(0) == 1 && fn(5) == 0,
                      "executes: sete sets AL from the zero flag");
            }

            /* setcc with a high-numbered byte register needs REX. Use SIL, not
             * SPL: SPL is the low byte of RSP, so a leaf that writes it and then
             * returns faults on the corrupted stack pointer. That is correct CPU
             * behaviour, not an encoder bug - the earlier draft of this test used
             * SPL and crashed for exactly that reason. */
            at = 0;
            at += umf_asm_encode("test rcx, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("setne sil", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("movzx eax, sil", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                int (*fn)(long long) = (int (*)(long long))page;
                CHECK(at > 0 && fn(0) == 0 && fn(5) == 1,
                      "executes: setne sil needs and gets a REX prefix");
            }

            /* The SPL form is still verified as an encoding (it is legal), just
             * never executed: writing SPL destroys RSP. */
            CHECK(bytes_eq("setge spl", R, (const uint8_t[]){0x40,0x0F,0x9D,0xC4}, 4),
                  "setge spl = 40 0F 9D C4 (legal, not executable in a ret leaf)");

            /* bsf: int first_bit(long long rcx) { bsf rax, rcx; ret } (count from 1) */
            at = 0;
            at += umf_asm_encode("bsf rax, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))page;
                CHECK(at > 0 && fn(0x10) == 4 && fn(1) == 0,
                      "executes: bsf finds the lowest set bit of a 64-bit register");
            }

            /* bsr: int last_bit(long long rcx) { bsr rax, rcx; ret } */
            at = 0;
            at += umf_asm_encode("bsr rax, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))page;
                CHECK(at > 0 && fn(0x11) == 4 && fn(0x8000) == 15,
                      "executes: bsr finds the highest set bit");
            }

            /* bts/btr/btc with an immediate bit index, plus bt to read it back.
             * long long bits(long long rcx) {
             *     bts rcx, 5; btr rcx, 0; btc rcx, 1; mov rax, rcx; ret } */
            at = 0;
            at += umf_asm_encode("bts rcx, 5", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("btr rcx, 0", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("btc rcx, 1", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("mov rax, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))page;
                /* 0b11 -> bts bit5 (0x23) -> btr bit0 (0x22) -> btc bit1 clears it (0x20) */
                CHECK(at > 0 && fn(0x3) == 0x20,
                      "executes: bts/btr/btc immediate forms change exactly the named bits");
            }

            /* xchg: long long swap(long long rcx) { mov rax, 0x99; xchg rax, rcx; ret }
             * returns the old rax, and leaves rax holding the incoming rcx. */
            at = 0;
            at += umf_asm_encode("mov rax, 0x99", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("xchg rax, rcx", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            at += umf_asm_encode("ret", (uint64_t)(page + at), page + at, 32, err, sizeof(err));
            {
                long long (*fn)(long long) = (long long (*)(long long))page;
                CHECK(at > 0 && fn(0x1234) == 0x1234,
                      "executes: xchg rax,rcx swaps without corrupting either operand");
            }

            VirtualFree(page, 0, MEM_RELEASE);
        }
    }
    /* ── widened ISA set: exact bytes and Zydis round-trip ──
     * Every form below is emitted by the trainer assembler. The bytes are
     * checked against the Intel encoding, then decoded back with Zydis so a
     * wrong opcode cannot pass as "some instruction". */
    CHECK(bytes_eq("adc eax, 1", R, (const uint8_t[]){0x83,0xD0,0x01}, 3), "adc eax,1 = 83 D0 01");
    CHECK(bytes_eq("sbb eax, 1", R, (const uint8_t[]){0x83,0xD8,0x01}, 3), "sbb eax,1 = 83 D8 01");
    CHECK(bytes_eq("adc rsp, 8", R, (const uint8_t[]){0x48,0x83,0xD4,0x08}, 4), "adc rsp,8 = 48 83 D4 08");
    CHECK(bytes_eq("sbb dword ptr [rbx+8], 1", R, (const uint8_t[]){0x83,0x5B,0x08,0x01}, 4),
          "sbb dword[rbx+8],1");
    CHECK(rt("adc eax, ebx", R, "adc", NULL), "adc eax,ebx round trip");
    CHECK(rt("sbb rax, r9", R, "sbb", NULL), "sbb rax,r9 round trip");

    CHECK(bytes_eq("sete al", R, (const uint8_t[]){0x0F,0x94,0xC0}, 3), "sete al = 0F 94 C0");
    CHECK(bytes_eq("setne bl", R, (const uint8_t[]){0x0F,0x95,0xC3}, 3), "setne bl");
    CHECK(bytes_eq("setz byte ptr [rbx]", R, (const uint8_t[]){0x0F,0x94,0x03}, 3), "setz [rbx]");
    CHECK(bytes_eq("seta al", R, (const uint8_t[]){0x0F,0x97,0xC0}, 3), "seta al");
    CHECK(rt("setl al", R, "setl", NULL), "setl round trip");
    CHECK(rt("setge spl", R, "setnl", "spl"), "setge spl needs REX (Zydis prints the setnl alias)");

    CHECK(bytes_eq("bsf eax, ebx", R, (const uint8_t[]){0x0F,0xBC,0xC3}, 3), "bsf eax,ebx");
    CHECK(bytes_eq("bsr rax, rcx", R, (const uint8_t[]){0x48,0x0F,0xBD,0xC1}, 4), "bsr rax,rcx");
    CHECK(rt("bsf r8d, dword ptr [rbx+4]", R, "bsf", NULL), "bsf mem round trip");
    CHECK(rt("bsr ax, bx", R, "bsr", NULL), "bsr 16-bit round trip");

    CHECK(bytes_eq("bt eax, ecx", R, (const uint8_t[]){0x0F,0xA3,0xC8}, 3), "bt eax,ecx");
    CHECK(bytes_eq("bt eax, 5", R, (const uint8_t[]){0x0F,0xBA,0xE0,0x05}, 4), "bt eax,5 = 0F BA E0 05");
    CHECK(bytes_eq("bts dword ptr [rbx], 3", R, (const uint8_t[]){0x0F,0xBA,0x2B,0x03}, 4), "bts [rbx],3");
    CHECK(bytes_eq("btr eax, 7", R, (const uint8_t[]){0x0F,0xBA,0xF0,0x07}, 4), "btr eax,7");
    CHECK(bytes_eq("btc eax, 1", R, (const uint8_t[]){0x0F,0xBA,0xF8,0x01}, 4), "btc eax,1");
    CHECK(bytes_eq("bts dword ptr [rbx], ecx", R, (const uint8_t[]){0x0F,0xAB,0x0B}, 3), "bts [rbx],ecx");
    CHECK(bytes_eq("btr eax, ecx", R, (const uint8_t[]){0x0F,0xB3,0xC8}, 3), "btr eax,ecx");
    CHECK(bytes_eq("btc eax, ecx", R, (const uint8_t[]){0x0F,0xBB,0xC8}, 3), "btc eax,ecx");
    CHECK(rt("bt rax, rdx", R, "bt", NULL), "bt 64-bit round trip");

    CHECK(bytes_eq("xchg eax, ecx", R, (const uint8_t[]){0x87,0xC8}, 2), "xchg eax,ecx");
    CHECK(bytes_eq("xchg rax, rcx", R, (const uint8_t[]){0x48,0x87,0xC8}, 3), "xchg rax,rcx");
    CHECK(bytes_eq("xchg byte ptr [rbx], al", R, (const uint8_t[]){0x86,0x03}, 2), "xchg [rbx],al");
    CHECK(rt("xchg dword ptr [rbx+4], edx", R, "xchg", NULL), "xchg mem,reg round trip");

    /* Rejections that must stay rejections. */
    CHECK(rejects("sete eax", R), "setcc refuses a non-byte register");
    CHECK(rejects("bsf ax, ebx", R), "bsf refuses mismatched operand sizes");
    CHECK(rejects("bt eax, cl", R), "bt refuses a byte-sized bit index");
    CHECK(rejects("xchg [rbx], [rcx]", R), "xchg refuses memory-to-memory");
    CHECK(rejects("adc eax", R), "adc refuses one operand");
}
