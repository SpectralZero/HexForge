// asm_docs.hpp — curated x64 mnemonic reference (~85 mnemonics), grouped syntax
// catalog, and cave templates for the Auto Asm editor (Area 2).
#pragma once

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace hx {

struct AsmDocEntry {
    const char* mnemonic;
    const char* group;
    const char* syntax;
    const char* summary;
};

struct AsmTemplateEntry {
    const char* name;
    const char* summary;
    const char* snippet;
};

inline const AsmDocEntry* asm_doc_table(size_t& count) {
    static const AsmDocEntry kDocs[] = {
        // Data Move
        {"mov",     "Data Move", "mov dst, src", "Copy register, immediate, or memory value into destination."},
        {"lea",     "Data Move", "lea r64, [base+idx*s+disp]", "Compute effective memory address without dereferencing."},
        {"movzx",   "Data Move", "movzx r32/r64, r/m8|16", "Zero-extend 8-bit or 16-bit source into 32/64-bit register."},
        {"movsx",   "Data Move", "movsx r32/r64, r/m8|16", "Sign-extend 8-bit or 16-bit source into 32/64-bit register."},
        {"movsxd",  "Data Move", "movsxd r64, r/m32", "Sign-extend 32-bit source into 64-bit register."},
        {"xchg",    "Data Move", "xchg r/m, r", "Exchange contents of two operands (implicit LOCK on memory)."},
        {"bswap",   "Data Move", "bswap r32|r64", "Reverse byte order of a 32-bit or 64-bit register (endian swap)."},
        {"cmove",   "Data Move", "cmove r, r/m", "Conditional move if equal (ZF=1). Also cmovz/cmovne/cmovg/cmovl/cmova/cmovb."},
        {"cmovne",  "Data Move", "cmovne r, r/m", "Conditional move if not equal (ZF=0)."},
        {"cmovg",   "Data Move", "cmovg r, r/m", "Conditional move if signed greater (ZF=0 and SF=OF)."},
        {"cmovge",  "Data Move", "cmovge r, r/m", "Conditional move if signed greater or equal (SF=OF)."},
        {"cmovl",   "Data Move", "cmovl r, r/m", "Conditional move if signed less (SF!=OF)."},
        {"cmovle",  "Data Move", "cmovle r, r/m", "Conditional move if signed less or equal (ZF=1 or SF!=OF)."},
        {"cmova",   "Data Move", "cmova r, r/m", "Conditional move if unsigned above (CF=0 and ZF=0)."},
        {"cmovae",  "Data Move", "cmovae r, r/m", "Conditional move if unsigned above or equal (CF=0)."},
        {"cmovb",   "Data Move", "cmovb r, r/m", "Conditional move if unsigned below (CF=1)."},
        {"cmovbe",  "Data Move", "cmovbe r, r/m", "Conditional move if unsigned below or equal (CF=1 or ZF=1)."},
        {"sete",    "Data Move", "sete r/m8", "Set byte to 1 if equal (ZF=1), else 0. Also setne/setg/setl/seta/setb."},
        {"setne",   "Data Move", "setne r/m8", "Set byte to 1 if not equal (ZF=0), else 0."},
        {"cdq",     "Data Move", "cdq", "Sign-extend EAX into EDX:EAX (before 32-bit idiv)."},
        {"cqo",     "Data Move", "cqo", "Sign-extend RAX into RDX:RAX (before 64-bit idiv)."},

        // Arithmetic
        {"add",     "Arithmetic", "add dst, src", "Add source to destination and update arithmetic flags."},
        {"sub",     "Arithmetic", "sub dst, src", "Subtract source from destination and update flags."},
        {"adc",     "Arithmetic", "adc dst, src", "Add source plus Carry Flag (CF) to destination."},
        {"sbb",     "Arithmetic", "sbb dst, src", "Subtract source plus Carry Flag (CF) from destination."},
        {"inc",     "Arithmetic", "inc r/m", "Increment operand by 1 (preserves CF)."},
        {"dec",     "Arithmetic", "dec r/m", "Decrement operand by 1 (preserves CF)."},
        {"neg",     "Arithmetic", "neg r/m", "Two's-complement negate operand."},
        {"imul",    "Arithmetic", "imul r, r/m[, imm]", "Signed integer multiply (1-, 2-, or 3-operand form)."},
        {"mul",     "Arithmetic", "mul r/m", "Unsigned multiply RAX/EAX by operand into RDX:RAX / EDX:EAX."},
        {"div",     "Arithmetic", "div r/m", "Unsigned divide RDX:RAX (or EDX:EAX) by operand."},
        {"idiv",    "Arithmetic", "idiv r/m", "Signed divide RDX:RAX (or EDX:EAX) by operand."},
        {"cmp",     "Arithmetic", "cmp a, b", "Compare operands (a - b) and set flags without storing result."},

        // Bitwise / Shift
        {"and",     "Bitwise/Shift", "and dst, src", "Bitwise AND; clears OF/CF and sets ZF/SF/PF."},
        {"or",      "Bitwise/Shift", "or dst, src", "Bitwise inclusive OR; clears OF/CF and sets ZF/SF/PF."},
        {"xor",     "Bitwise/Shift", "xor dst, src", "Bitwise exclusive OR (xor reg, reg zeroes a register)."},
        {"not",     "Bitwise/Shift", "not r/m", "Bitwise one's-complement NOT (does not affect flags)."},
        {"test",    "Bitwise/Shift", "test a, b", "Bitwise AND to set flags (ZF/SF/PF) without storing result."},
        {"shl",     "Bitwise/Shift", "shl r/m, imm8|cl", "Shift bits left (multiply by 2^n), shifting 0s into LSB."},
        {"sal",     "Bitwise/Shift", "sal r/m, imm8|cl", "Arithmetic shift left (alias for shl)."},
        {"shr",     "Bitwise/Shift", "shr r/m, imm8|cl", "Logical shift right (unsigned divide by 2^n)."},
        {"sar",     "Bitwise/Shift", "sar r/m, imm8|cl", "Arithmetic shift right (preserves sign bit)."},
        {"rol",     "Bitwise/Shift", "rol r/m, imm8|cl", "Rotate bits left."},
        {"ror",     "Bitwise/Shift", "ror r/m, imm8|cl", "Rotate bits right."},
        {"rcl",     "Bitwise/Shift", "rcl r/m, imm8|cl", "Rotate left through Carry Flag (CF)."},
        {"rcr",     "Bitwise/Shift", "rcr r/m, imm8|cl", "Rotate right through Carry Flag (CF)."},
        {"bt",      "Bitwise/Shift", "bt r/m, r|imm8", "Copy selected bit into Carry Flag (CF)."},
        {"bts",     "Bitwise/Shift", "bts r/m, r|imm8", "Copy selected bit into CF and set it to 1."},
        {"btr",     "Bitwise/Shift", "btr r/m, r|imm8", "Copy selected bit into CF and reset it to 0."},
        {"btc",     "Bitwise/Shift", "btc r/m, r|imm8", "Copy selected bit into CF and toggle (complement) it."},
        {"bsf",     "Bitwise/Shift", "bsf r, r/m", "Bit scan forward: index of least significant set bit."},
        {"bsr",     "Bitwise/Shift", "bsr r, r/m", "Bit scan reverse: index of most significant set bit."},

        // Control Flow
        {"jmp",     "Control Flow", "jmp label|addr|r64", "Unconditional jump (rel32 within +/-2 GB or indirect)."},
        {"jmpabs",  "Control Flow", "jmpabs addr64", "14-byte absolute indirect jump (FF 25 00000000 + dq addr)."},
        {"call",    "Control Flow", "call label|addr|r64", "Push return address and jump to target procedure."},
        {"ret",     "Control Flow", "ret [imm16]", "Pop return address from stack and resume caller."},
        {"je",      "Control Flow", "je label", "Jump if equal (ZF=1). Alias: jz."},
        {"jz",      "Control Flow", "jz label", "Jump if zero (ZF=1). Alias: je."},
        {"jne",     "Control Flow", "jne label", "Jump if not equal (ZF=0). Alias: jnz."},
        {"jnz",     "Control Flow", "jnz label", "Jump if not zero (ZF=0). Alias: jne."},
        {"jg",      "Control Flow", "jg label", "Jump if signed greater (ZF=0 and SF=OF)."},
        {"jge",     "Control Flow", "jge label", "Jump if signed greater or equal (SF=OF)."},
        {"jl",      "Control Flow", "jl label", "Jump if signed less (SF!=OF)."},
        {"jle",     "Control Flow", "jle label", "Jump if signed less or equal (ZF=1 or SF!=OF)."},
        {"ja",      "Control Flow", "ja label", "Jump if unsigned above (CF=0 and ZF=0)."},
        {"jae",     "Control Flow", "jae label", "Jump if unsigned above or equal (CF=0)."},
        {"jb",      "Control Flow", "jb label", "Jump if unsigned below (CF=1)."},
        {"jbe",     "Control Flow", "jbe label", "Jump if unsigned below or equal (CF=1 or ZF=1)."},
        {"js",      "Control Flow", "js label", "Jump if sign flag set (SF=1, negative)."},
        {"jns",     "Control Flow", "jns label", "Jump if sign flag clear (SF=0, non-negative)."},
        {"jo",      "Control Flow", "jo label", "Jump if overflow flag set (OF=1)."},
        {"jno",     "Control Flow", "jno label", "Jump if overflow flag clear (OF=0)."},
        {"nop",     "Control Flow", "nop", "No operation (1-byte 0x90)."},
        {"int3",    "Control Flow", "int3", "Software breakpoint trap (0xCC)."},
        {"ud2",     "Control Flow", "ud2", "Undefined instruction trap (0F 0B)."},

        // Stack / Flags
        {"push",    "Stack/Flags", "push r64|imm32", "Decrement RSP by 8 and store qword on stack."},
        {"pop",     "Stack/Flags", "pop r64", "Load qword from [RSP] into register and increment RSP by 8."},
        {"pushfq",  "Stack/Flags", "pushfq", "Push 64-bit RFLAGS register onto stack."},
        {"popfq",   "Stack/Flags", "popfq", "Pop 64-bit RFLAGS register from stack."},
        {"leave",   "Stack/Flags", "leave", "Set RSP=RBP then pop RBP (standard frame epilogue)."},
        {"clc",     "Stack/Flags", "clc", "Clear Carry Flag (CF=0)."},
        {"stc",     "Stack/Flags", "stc", "Set Carry Flag (CF=1)."},
        {"pushad",  "Stack/Flags", "pushad", "HexForge macro: save volatile GP regs, RFLAGS, and XMM0-5."},
        {"popad",   "Stack/Flags", "popad", "HexForge macro: restore registers saved by pushad."},

        // SSE Float / Double
        {"movss",     "SSE Float/Double", "movss xmm, xmm/m32", "Move scalar 32-bit float between XMM register and XMM/memory."},
        {"movsd",     "SSE Float/Double", "movsd xmm, xmm/m64", "Move scalar 64-bit double between XMM register and XMM/memory."},
        {"movaps",    "SSE Float/Double", "movaps xmm, xmm/m128", "Move 16-byte aligned packed floats."},
        {"movups",    "SSE Float/Double", "movups xmm, xmm/m128", "Move unaligned 16-byte packed floats."},
        {"addss",     "SSE Float/Double", "addss xmm, xmm/m32", "Add scalar 32-bit float."},
        {"subss",     "SSE Float/Double", "subss xmm, xmm/m32", "Subtract scalar 32-bit float."},
        {"mulss",     "SSE Float/Double", "mulss xmm, xmm/m32", "Multiply scalar 32-bit float."},
        {"divss",     "SSE Float/Double", "divss xmm, xmm/m32", "Divide scalar 32-bit float."},
        {"addsd",     "SSE Float/Double", "addsd xmm, xmm/m64", "Add scalar 64-bit double."},
        {"subsd",     "SSE Float/Double", "subsd xmm, xmm/m64", "Subtract scalar 64-bit double."},
        {"mulsd",     "SSE Float/Double", "mulsd xmm, xmm/m64", "Multiply scalar 64-bit double."},
        {"divsd",     "SSE Float/Double", "divsd xmm, xmm/m64", "Divide scalar 64-bit double."},
        {"comiss",    "SSE Float/Double", "comiss xmm, xmm/m32", "Compare scalar floats and set EFLAGS (ZF/PF/CF)."},
        {"ucomiss",   "SSE Float/Double", "ucomiss xmm, xmm/m32", "Unordered compare scalar floats and set EFLAGS."},
        {"comisd",    "SSE Float/Double", "comisd xmm, xmm/m64", "Compare scalar doubles and set EFLAGS."},
        {"ucomisd",   "SSE Float/Double", "ucomisd xmm, xmm/m64", "Unordered compare scalar doubles and set EFLAGS."},
        {"cvtsi2ss",  "SSE Float/Double", "cvtsi2ss xmm, r/m32|64", "Convert signed int32/int64 to scalar float in XMM."},
        {"cvtsi2sd",  "SSE Float/Double", "cvtsi2sd xmm, r/m32|64", "Convert signed int32/int64 to scalar double in XMM."},
        {"cvttss2si", "SSE Float/Double", "cvttss2si r32|64, xmm/m32", "Convert scalar float to signed int32/int64 (truncate)."},
        {"cvttsd2si", "SSE Float/Double", "cvttsd2si r32|64, xmm/m64", "Convert scalar double to signed int32/int64 (truncate)."},

        // Directives & Raw Data
        {"alloc",         "Directives", "alloc(name, size[, near])", "Reserve a near code cave inside the target process."},
        {"label",         "Directives", "label(name)", "Declare a symbolic label resolved later by 'name:'."},
        {"define",        "Directives", "define(name, expr)", "Define a compile-time constant expression."},
        {"assert",        "Directives", "assert(addr, hex bytes)", "Verify expected target bytes before patching; fails closed on mismatch."},
        {"aobscanmodule", "Directives", "aobscanmodule(sym, mod, pat)", "Locate a unique AOB signature inside a loaded module."},
        {"aobscan",       "Directives", "aobscan(sym, pat)", "Locate a unique AOB signature in process memory."},
        {"db",            "Directives", "db 90 90 ...", "Emit raw byte(s) (hex by default)."},
        {"dw",            "Directives", "dw 1234", "Emit raw 16-bit word(s)."},
        {"dd",            "Directives", "dd 12345678", "Emit raw 32-bit dword(s)."},
        {"dq",            "Directives", "dq 00007FF600001000", "Emit raw 64-bit qword(s)."},
    };
    count = sizeof(kDocs) / sizeof(kDocs[0]);
    return kDocs;
}

inline const char* asm_doc_lookup(const std::string& token) {
    size_t n = 0;
    const AsmDocEntry* docs = asm_doc_table(n);
    for (size_t i = 0; i < n; ++i) {
        if (_stricmp(docs[i].mnemonic, token.c_str()) == 0)
            return docs[i].summary;
    }
    return nullptr;
}

inline const AsmTemplateEntry* asm_template_table(size_t& count) {
    static const AsmTemplateEntry kTemplates[] = {
        {"NOP (3 bytes)", "Three 1-byte NOPs",
         "// template: NOP (3 bytes)\n  nop\n  nop\n  nop\n"},
        {"NOP (5 bytes)", "Five 1-byte NOPs (replaces a 5-byte call/jmp)",
         "// template: NOP (5 bytes)\n  nop\n  nop\n  nop\n  nop\n  nop\n"},
        {"NOP (14 bytes)", "Fourteen 1-byte NOPs",
         "// template: NOP (14 bytes)\n  db 90 90 90 90 90 90 90 90 90 90 90 90 90 90\n"},
        {"JMP to label", "Jump to continuation label",
         "// template: JMP to label\n  jmp returnhere\n"},
        {"MOV eax, imm32", "Load a 32-bit constant into EAX",
         "// template: MOV eax, imm32\n  mov eax, 999\n"},
        {"CMP + branch", "Compare a field and skip on match (Expert)",
         "// template: CMP + branch\n  cmp dword ptr [rcx+0x20], 0\n  jle skip_mod\n  mov dword ptr [rcx+0x20], 999\nskip_mod:\n"},
        {"CALL target", "Call helper address (Expert)",
         "// template: CALL target\n  call 0x7FF600001000\n"},
        {"RET", "Return from function",
         "// template: RET\n  ret\n"},
        {"PUSH/POP save", "Save and restore RAX + RFLAGS cleanly",
         "// template: PUSH/POP save\n  push rax\n  pushfq\n  // your logic here\n  popfq\n  pop rax\n"},
        {"mov [rcx+off], val", "Write an immediate dword to an object field",
         "// template: mov [rcx+off], val\n  mov dword ptr [rcx+0x20], 999\n"},
    };
    count = sizeof(kTemplates) / sizeof(kTemplates[0]);
    return kTemplates;
}

} // namespace hx
