#include "code_effects.hpp"

#include <Zydis/Zydis.h>

namespace hx {

bool mnemonic_is_flag_neutral(uint16_t m) noexcept {
    switch (m) {
        // Integer moves and address computation: never touch flags.
        case ZYDIS_MNEMONIC_MOV:
        case ZYDIS_MNEMONIC_MOVZX:
        case ZYDIS_MNEMONIC_MOVSX:
        case ZYDIS_MNEMONIC_MOVSXD:
        case ZYDIS_MNEMONIC_LEA:
        case ZYDIS_MNEMONIC_NOP:
        case ZYDIS_MNEMONIC_ENDBR64:
        case ZYDIS_MNEMONIC_ENDBR32:
        case ZYDIS_MNEMONIC_PUSH:
        case ZYDIS_MNEMONIC_POP:
        case ZYDIS_MNEMONIC_XCHG:
        // Conditional set/move read flags but do not write them. Zydis uses the
        // canonical spellings (SETZ for sete, SETNZ for setne, SETNBE for seta, ...).
        case ZYDIS_MNEMONIC_SETO:   case ZYDIS_MNEMONIC_SETNO:
        case ZYDIS_MNEMONIC_SETB:   case ZYDIS_MNEMONIC_SETNB:
        case ZYDIS_MNEMONIC_SETZ:   case ZYDIS_MNEMONIC_SETNZ:
        case ZYDIS_MNEMONIC_SETBE:  case ZYDIS_MNEMONIC_SETNBE:
        case ZYDIS_MNEMONIC_SETS:   case ZYDIS_MNEMONIC_SETNS:
        case ZYDIS_MNEMONIC_SETP:   case ZYDIS_MNEMONIC_SETNP:
        case ZYDIS_MNEMONIC_SETL:   case ZYDIS_MNEMONIC_SETNL:
        case ZYDIS_MNEMONIC_SETLE:  case ZYDIS_MNEMONIC_SETNLE:
        case ZYDIS_MNEMONIC_CMOVO:  case ZYDIS_MNEMONIC_CMOVNO:
        case ZYDIS_MNEMONIC_CMOVB:  case ZYDIS_MNEMONIC_CMOVNB:
        case ZYDIS_MNEMONIC_CMOVZ:  case ZYDIS_MNEMONIC_CMOVNZ:
        case ZYDIS_MNEMONIC_CMOVBE: case ZYDIS_MNEMONIC_CMOVNBE:
        case ZYDIS_MNEMONIC_CMOVS:  case ZYDIS_MNEMONIC_CMOVNS:
        case ZYDIS_MNEMONIC_CMOVP:  case ZYDIS_MNEMONIC_CMOVNP:
        case ZYDIS_MNEMONIC_CMOVL:  case ZYDIS_MNEMONIC_CMOVNL:
        case ZYDIS_MNEMONIC_CMOVLE: case ZYDIS_MNEMONIC_CMOVNLE:
        // SSE/AVX moves: no EFLAGS effect.
        case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS:
        case ZYDIS_MNEMONIC_MOVAPD: case ZYDIS_MNEMONIC_MOVUPD:
        case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVDQU:
        case ZYDIS_MNEMONIC_MOVSS:  case ZYDIS_MNEMONIC_MOVSD:
            return true;
        default:
            return false;
    }
}

namespace {

bool is_rsp(uint16_t reg) noexcept {
    return reg == ZYDIS_REGISTER_RSP || reg == ZYDIS_REGISTER_ESP || reg == ZYDIS_REGISTER_SP;
}

bool is_push(ZydisMnemonic m) noexcept {
    return m == ZYDIS_MNEMONIC_PUSH || m == ZYDIS_MNEMONIC_PUSHF ||
           m == ZYDIS_MNEMONIC_PUSHFD || m == ZYDIS_MNEMONIC_PUSHFQ ||
           m == ZYDIS_MNEMONIC_PUSHA || m == ZYDIS_MNEMONIC_PUSHAD;
}

bool is_pop(ZydisMnemonic m) noexcept {
    return m == ZYDIS_MNEMONIC_POP || m == ZYDIS_MNEMONIC_POPF ||
           m == ZYDIS_MNEMONIC_POPFD || m == ZYDIS_MNEMONIC_POPFQ ||
           m == ZYDIS_MNEMONIC_POPA || m == ZYDIS_MNEMONIC_POPAD;
}

bool is_control_transfer(ZydisMnemonic m) noexcept {
    return m == ZYDIS_MNEMONIC_CALL || m == ZYDIS_MNEMONIC_RET ||
           m == ZYDIS_MNEMONIC_LEAVE ||
           m == ZYDIS_MNEMONIC_INT || m == ZYDIS_MNEMONIC_INT3 ||
           m == ZYDIS_MNEMONIC_INT1 || m == ZYDIS_MNEMONIC_IRET ||
           m == ZYDIS_MNEMONIC_IRETD || m == ZYDIS_MNEMONIC_IRETQ;
}

} // namespace

CodeEffects analyze_code(const uint8_t* code, size_t length) {
    CodeEffects effects;
    if (!code || length == 0) { effects.decoded = false; effects.detail = "no bytes"; return effects; }
    // Start neutral; any non-neutral instruction flips this to true. An
    // undecodable/empty sequence keeps the conservative true default above.
    effects.writesFlags = false;

    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    size_t offset = 0;
    int pushes = 0, pops = 0;
    bool sawInstruction = false;
    while (offset < length) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, code + offset, length - offset, &ins, ops))) {
            effects.decoded = false;
            effects.detail = "an instruction could not be decoded";
            return effects;
        }
        sawInstruction = true;

        if (!mnemonic_is_flag_neutral(ins.mnemonic)) {
            effects.writesFlags = true;
            if (effects.detail.empty()) effects.detail = "changes CPU flags";
        }

        const auto mnemonic = static_cast<ZydisMnemonic>(ins.mnemonic);
        if (is_push(mnemonic)) { ++pushes; effects.touchesStack = true; }
        if (is_pop(mnemonic)) { ++pops; effects.touchesStack = true; }
        if (is_control_transfer(mnemonic)) {
            effects.hasControlTransfer = true;
            effects.touchesStack = true;
            effects.stackBalanced = false;
            if (effects.detail.empty()) effects.detail = "calls, returns, or otherwise changes the stack";
        }

        for (ZyanU8 i = 0; i < ins.operand_count_visible; ++i) {
            const auto& op = ops[i];
            if (op.type == ZYDIS_OPERAND_TYPE_REGISTER && is_rsp(op.reg.value) &&
                (op.actions & (ZYDIS_OPERAND_ACTION_WRITE | ZYDIS_OPERAND_ACTION_CONDWRITE))) {
                effects.writesRsp = true;
                effects.touchesStack = true;
                effects.stackBalanced = false;
                if (effects.detail.empty()) effects.detail = "writes the stack pointer";
            }
        }

        offset += ins.length;
    }

    if (!sawInstruction) { effects.decoded = false; effects.detail = "no instructions"; return effects; }
    if (pushes != pops) {
        effects.stackBalanced = false;
        if (effects.detail.empty())
            effects.detail = "unbalanced push/pop (" + std::to_string(pushes) + " pushed, " +
                             std::to_string(pops) + " popped)";
    }
    return effects;
}

} // namespace hx
